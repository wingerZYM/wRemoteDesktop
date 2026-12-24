"""Measure one synthetic scroll stop using Viewer marker reads and cropped P6 images."""
import argparse
import csv
import json
import math
import zipfile
from pathlib import Path

import replay_video


SAMPLES = (1000, 3000, 6000, 10000)


def read_crop(path):
    # The synthetic Viewer probe writes tightly packed, 8-bit RGB crops.
    with path.open("rb") as f:
        if f.readline(16).strip() != b"P6":
            raise ValueError("expected a P6 crop")
        w, h = map(int, f.readline(32).split())
        if min(w, h) < 8 or w * h > 1024 * 1024 or f.readline(16).strip() != b"255":
            raise ValueError("invalid crop dimensions or pixel depth")
        data = f.read(3 * w * h + 1)
        if len(data) != 3 * w * h:
            raise ValueError("crop length does not match dimensions")
    return (w, h), [.2126 * r + .7152 * g + .0722 * b
                    for r, g, b in zip(data[::3], data[1::3], data[2::3])]


def text_ssim(reference, crop):
    """Match the historical metric. Select text blocks from the reference only."""
    size, ref = reference
    if size != crop[0]:
        raise ValueError("text crop size changed")
    w, h = size
    score = 0
    blocks = 0
    for y in range(0, h - 7, 8):
        for x in range(0, w - 7, 8):
            indices = [(y + j) * w + x + i for j in range(8) for i in range(8)]
            a = [ref[i] for i in indices]
            if max(a) - min(a) < 56:
                continue
            b = [crop[1][i] for i in indices]
            u, v = sum(a) / 64, sum(b) / 64
            var_a = sum(p * p for p in a) / 64 - u * u
            var_b = sum(p * p for p in b) / 64 - v * v
            cov = sum(p * q for p, q in zip(a, b)) / 64 - u * v
            score += ((2 * u * v + 6.5025) * (2 * cov + 58.5225)
                      / ((u * u + v * v + 6.5025) * (var_a + var_b + 58.5225)))
            blocks += 1
    if not blocks:
        raise ValueError("no text blocks in reference")
    return round(score / blocks, 5), blocks


def timestamp(value):
    t = float(value)
    if not math.isfinite(t) or t < 0:
        raise ValueError("invalid timestamp")
    return t


def timeline(path):
    # Ignore setup and teardown stops. A run contains just one scroll.
    started = stop = ack = None
    samples = {}
    with path.open() as f:
        for line in f:
            fields = line.split()
            if len(fields) < 2:
                continue
            if fields[1:] == ["SHAPE/PAGE", "scroll"]:
                if started is not None:
                    raise ValueError("multiple scrolls in one run")
                started = timestamp(fields[0])
            elif started is not None and fields[1:] == ["SHAPE/PAGE", "stop"] and stop is None:
                stop = timestamp(fields[0])
            elif fields[1:] == ["STOPACK"]:
                if ack is not None or stop is None:
                    raise ValueError("unexpected stop acknowledgement")
                ack = timestamp(fields[0])
            elif len(fields) == 3 and fields[1] == "CMD" and fields[2].startswith("sample"):
                ms = int(fields[2][6:])
                if ack is None or ms in samples:
                    raise ValueError("unexpected or duplicate sample")
                samples[ms] = timestamp(fields[0])
    if ack is None or not started < stop <= ack:
        raise ValueError("missing or out-of-order stop events")
    return stop, ack, samples


def decode_stripe(raw):
    """Decode eight rows of the synthetic marker, most significant pixel first."""
    stripe = bytes.fromhex(raw)
    if len(stripe) != 8:
        raise ValueError("expected eight marker rows")
    if stripe[:2] != b"\xaa\xd3" or stripe[7] != 101:
        return None
    check = stripe[2] ^ stripe[3] ^ stripe[4] ^ 90
    if stripe[5] != check or stripe[6] != 255 - check:
        return None
    return int.from_bytes(stripe[2:5], "big")


def marker_reads(path):
    with path.open(newline="") as f:
        reader = csv.DictReader(f)
        fields = set(reader.fieldnames or [])
        if "utc" not in fields or not fields.intersection({"stripe_hex", "source_ms_low24"}):
            raise ValueError("missing marker columns")
        previous = -1
        for row in reader:
            t = timestamp(row["utc"])
            if t <= previous:
                raise ValueError("marker clock did not advance")
            previous = t
            if "stripe_hex" in fields:
                value = decode_stripe(row["stripe_hex"]) if row["stripe_hex"] else None
                if value is None:
                    continue
            else:
                # Legacy probes did the same checks before writing the ID.
                if row["source_ms_low24"] == "":
                    continue
                value = int(row["source_ms_low24"])
            if not 0 <= value < 1 << 24:
                raise ValueError("invalid marker")
            yield t, value


def measure(run, reference, marker, tolerance_ms=100):
    if not 0 <= marker < 1 << 24 or not 0 < tolerance_ms < 1000:
        raise ValueError("use a 24-bit marker and a tolerance of 1–999 ms")
    stop, ack, times = timeline(run.parent / (run.name + ".log"))
    frames = list(marker_reads(run / "frames.csv"))
    matches = [t for t, value in frames if value == marker]
    if matches and matches[0] <= stop:
        raise ValueError("end marker visible before stop")
    first = round((matches[0] - stop) * 1000) if matches else None
    status = "missing"
    if matches:
        status = "arrived" if frames[-1][1] == marker else "replaced"
    result = dict(endpoint=status, first_ms=first, marker_reads=len(matches), samples={})
    ref = read_crop(reference)
    for ms in SAMPLES:
        sample = result["samples"][str(ms)] = dict(status="missing", ssim=None)
        path = run / f"sample{ms}.ppm"
        if ms not in times or not path.is_file():
            continue
        t = times[ms]
        error = round((t - ack) * 1000 - ms, 3)
        sample["timing_error_ms"] = error
        last = next(((at, value) for at, value in reversed(frames) if at <= t), None)
        if abs(error) > tolerance_ms:
            sample["status"] = "mistimed"
        elif not last or last[1] != marker:
            sample["status"] = "unconfirmed"
        elif round((t - last[0]) * 1000, 3) > tolerance_ms:
            sample["status"] = "stale"
        else:
            score, blocks = text_ssim(ref, read_crop(path))
            sample.update(status="scored", ssim=score, blocks=blocks)
    return result


def source_timing(row, arm, start, ack_ms):
    """Use capture completion as a proxy. STOPACK only scores the estimate."""
    previous = row.get("source_previous_ms")
    changed = row.get("source_changed_ms")
    quiet = row.get("source_quiet_ms")
    if (None in (previous, changed, quiet) or
            not 0 <= previous < changed < quiet <= arm or
            changed - previous > 250 or quiet - changed > 250 or arm - changed > 5000):
        return None
    return dict(detection_ms=arm - changed, input_ms=start - changed,
                from_previous_ms=start - previous, from_quiet_ms=start - quiet,
                error_ms=ack_ms - changed, ack_in_window=previous <= ack_ms <= quiet)


def host_timeline(rows, ack_ms):
    """Align Host interval ends to STOPACK. Never infer which frame a crop shows."""
    if ack_ms < 0 or not rows or not rows[0]["elapsed_ms"] <= ack_ms < rows[-1]["elapsed_ms"]:
        raise ValueError("Host samples must bracket STOPACK")
    result = []
    # Include the two seconds after the last crop to expose late delivery.
    for prev, row in zip(rows, rows[1:]):
        t = row["elapsed_ms"] - ack_ms
        if not 0 < t <= 12500:
            continue
        valid = (row["state"] != "baseline" and row["streams"] == 1 and
                 row.get("adaptive_epoch") == prev.get("adaptive_epoch"))
        item = dict(end_ms=t, interval_ms=row.get("sample_ms") if valid else None)
        for key in ("encoded_frames", "key_frames", "encoded_bytes", "primary_bytes",
                    "retry_bytes", "pli_delta", "h264_refine_allowed"):
            item[key] = row.get(key) if valid else None
        for key in ("refined_frames", "h264_refine_sent", "h264_refine_skipped",
                    "h264_refine_rejected", "h264_refine_bytes", "h264_budget_skipped",
                    "h264_budget_limited", "h264_recheck_requested",
                    "h264_recheck_polled", "h264_recheck_allowed"):
            item[key] = (row[key] - prev[key] if valid and key in prev and key in row
                         and row[key] >= prev[key] else None)
        # The Host timestamps denote a request and its consumption, not a
        # completed IDR. Only the second part has a two-second lifetime.
        arm = row.get("h264_stop_arm_ms")
        start = row.get("h264_stop_input_ms")
        if (valid and arm is not None and start is not None
                and ack_ms <= arm <= start and start - arm < 2000
                and prev["elapsed_ms"] <= start <= row["elapsed_ms"]):
            item["stop_origin"] = dict(arm_ms=arm - ack_ms, input_ms=start - ack_ms,
                                       dispatch_ms=start - arm)
            source = source_timing(row, arm, start, ack_ms)
            if source is not None:
                item["source_stop"] = source
        # Feedback is asynchronous. A repeated sequence is the same report,
        # not an additional painted frame or a zero-frame observation.
        fresh = (valid and row.get("visible") and row.get("feedback_sequence", 0)
                 > prev.get("feedback_sequence", 0)
                 and row.get("feedback_stream") == prev.get("feedback_stream"))
        for key in ("feedback_sequence", "feedback_ms", "decoded_frames", "painted_frames"):
            item[key] = row.get(key) if fresh else None
        result.append(item)
    if not result:
        raise ValueError("no Host samples near STOPACK")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path, help="one run directory with a sibling RUN.log")
    parser.add_argument("--reference", type=Path, required=True, help="matching lossless P6 text crop")
    parser.add_argument("--marker", type=lambda s: int(s, 0), required=True,
                        help="independent 24-bit end marker from the source")
    parser.add_argument("--tolerance-ms", type=int, default=100)
    parser.add_argument("--host-log", type=Path, help="matching Host video samples")
    parser.add_argument("--ack-ms", type=int, help="STOPACK on the Host elapsed_ms clock")
    parser.add_argument("--require-text", action="store_true",
                        help="also require a scored 10-second sample with SSIM >= 0.85")
    args = parser.parse_args()
    if (args.ack_ms is None) != (args.host_log is None):
        parser.error("supply --host-log and --ack-ms together")
    try:
        result = measure(args.run, args.reference, args.marker, args.tolerance_ms)
        if args.host_log is not None:
            rows = list(replay_video.replay(replay_video.records(args.host_log)))
            result["host_intervals"] = host_timeline(rows, args.ack_ms)
    except (OSError, ValueError, TypeError, csv.Error, zipfile.BadZipFile) as exc:
        parser.error(str(exc))
    print(json.dumps(result))
    if result["endpoint"] != "arrived":
        return 1
    score = result["samples"]["10000"]["ssim"]
    return int(args.require_text and (score is None or score < .85))


if __name__ == "__main__":
    raise SystemExit(main())
