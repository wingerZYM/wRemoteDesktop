"""Replay one Host diagnostics ZIP, video_samples.jsonl or session log as CSV."""
import argparse
import csv
import json
from pathlib import Path
import re
import subprocess
import sys
import zipfile


ENUMS = {
    "device_reason": {"waiting", "mode", "hidden", "idle", "network",
                      "recovery", "references", "host", "decode", "paint", "spare", "hold", "restore", "low-rate"},
    "adapt_reason": {"missing", "idle", "hold", "stable", "raise", "congested", "severe", "cooldown"},
    "route": {"direct", "relay"},
    "transport": {"tcp", "tls", "udp"},
    "encoder_codec": {"AV1", "H264", "VP8", "VP9"},
    "encoder_backend": {"hardware", "software", "libaom", "OpenH264"},
    "encoder_path": {"vea", "native"},
}
EPOCH = ("route_epoch", "encoder_epoch", "streams")
BASE = ("elapsed_ms", *EPOCH)
METRICS = ("feedback_sequence", "feedback_stream", "feedback_ms", "visible", "quality",
           "complete_frames", "decode_input", "decoded_frames", "painted_frames",
           "decode_us", "paint_us", "decode_errors", "no_output", "decoder_fallbacks",
           "viewer_pli", "render_path", "target_fps", "scale_percent",
           "host_capture_us", "host_scale_us", "host_encode_us", "host_encoded_fps",
           "adaptive_write", "adaptive_epoch", "hard_bps", "proposed_bps", "applied_bps",
           "applied_ok", "baseline_ms", "excess_ms", "retry_permille", "moving", "refined_frames",
           "encoder_moving", "capture_moving",
           "width", "height", "limit_bps", "limit_ok", "start_bps",
           "sender_limit_bps", "sender_ok", "sender_count", "sender_failures",
           "available_bps", "pair_rtt_ms", "requested_video_bps",
           "adjusted_video_bps", "encoder_request_bps", "vt_average_bps")
DELTAS = ("sample_ms", "encoded_bytes", "encoded_frames", "key_frames",
          "primary_bytes", "retry_bytes", "nack_delta", "pli_delta")
COLUMNS = (*BASE, "state", *ENUMS, *METRICS, *DELTAS, "encoded_bps",
           "primary_bps", "retry_bps", "retry_pct")
LINE = re.compile(r"^(?:[0-9.]+\s+)?VIDEO_SAMPLE (.*)$")


def records(path):
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as archive:
            if "video_samples.jsonl" not in archive.namelist():
                raise ValueError("ZIP has no Host video samples")
            info = archive.getinfo("video_samples.jsonl")
            if info.file_size > 10 * 1024 * 1024:
                raise ValueError("video history exceeds archive limit")
            with archive.open(info) as stream:
                yield from parse(stream)
    else:
        with path.open("rb") as stream:
            yield from parse(stream)


def parse(stream):
    for line_number, raw in enumerate(stream, 1):
        line = raw.decode("utf-8", "replace").strip()
        match = LINE.fullmatch(line)
        if not match and not line.startswith("{"):
            continue
        try:
            data = json.loads(match.group(1) if match else line)
            if not isinstance(data, dict) or data.get("schema") != 1:
                raise ValueError
            row = {}
            for key in (*BASE, *METRICS, *DELTAS):
                if key in data:
                    value = str(data[key])
                    if not re.fullmatch(r"[0-9]{1,13}", value):
                        raise ValueError
                    row[key] = int(value)
            for key, choices in ENUMS.items():
                if key in data:
                    if data[key] not in choices:
                        raise ValueError
                    row[key] = data[key]
            if not all(key in row for key in BASE):
                raise ValueError
        except (TypeError, ValueError, RecursionError):
            raise ValueError(f"invalid video record on line {line_number}") from None
        yield row


def replay(samples):
    """Use the sender's monotonic time. Missing counters never imply zero."""
    previous = None
    for sample in samples:
        row = dict(sample)
        elapsed = row["elapsed_ms"]
        if previous and elapsed <= previous["elapsed_ms"]:
            continue
        ms = row.get("sample_ms", 0)
        valid = (previous and 0 < ms <= 3000 and row["streams"] > 0
                 and elapsed - previous["elapsed_ms"] == ms
                 and all(row[k] == previous[k] for k in EPOCH)
                 and all(k in row for k in DELTAS)
                 and row["key_frames"] <= row["encoded_frames"])
        previous = sample
        if not valid:
            for key in DELTAS:
                row.pop(key, None)
            row["state"] = "baseline"
        else:
            for name in ("encoded", "primary", "retry"):
                row[name + "_bps"] = (row[name + "_bytes"] * 8000 + ms // 2) // ms
            total = row["primary_bytes"] + row["retry_bytes"]
            if total:
                row["retry_pct"] = f'{100 * row["retry_bytes"] / total:.3f}'
            row["state"] = "active" if total or row["encoded_frames"] else "idle"
        yield row


def validate_limit(row, limit):
    if (row.get("limit_bps") != limit or row.get("limit_ok") != 1
            or row.get("sender_limit_bps") != limit or row.get("sender_ok") != 1
            or not row.get("sender_count") or row.get("sender_failures") != 0):
        raise ValueError(f'limit write missing or failed at {row["elapsed_ms"]} ms')
    if row["encoded_frames"] and not 0 < row.get("encoder_request_bps", 0) <= limit:
        raise ValueError(f'encoder request outside budget at {row["elapsed_ms"]} ms')


def decisions(rows, binary, hard):
    """Replay the production controller. Older samples lack dirty rectangles."""
    lines = []
    for row in rows:
        moving = row.get("moving", int(row.get("encoded_frames", 0) > 2))
        data = (row["elapsed_ms"], row.get("adaptive_epoch", row["route_epoch"]),
                row.get("hard_bps", hard), row.get("pair_rtt_ms", -1),
                row.get("encoder_moving", moving),
                *(row.get(key, 0) for key in ("sample_ms", "primary_bytes",
                                              "retry_bytes", "pli_delta",
                                              "encoded_frames", "key_frames",
                                              "encoded_bytes")),
                row.get("available_bps", -1) if row["streams"] == 1 else -1,
                row.get("capture_moving", 0) if row["streams"] == 1 else 0,
                int(row.get("device_reason") == "low-rate"))
        lines.append(" ".join(map(str, data)) + "\n")
    result = subprocess.run([binary, "--replay", "--with-bandwidth", "--with-capture",
                             "--with-scale"],
                            text=True, input="".join(lines), capture_output=True,
                            timeout=30, check=True)
    for row, line in zip(rows, result.stdout.splitlines(), strict=True):
        time, reason, cap = line.split()
        if int(time) != row["elapsed_ms"]:
            raise ValueError("controller replay timeline mismatch")
        yield dict(row, replay_reason=reason, replay_bps=int(cap))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--expect-limit-bps", type=int,
                        help="check fixed PC, sender and encoder budgets on active intervals")
    parser.add_argument("--controller", type=Path, help="path to adaptive_video_test")
    parser.add_argument("--hard-bps", type=int, default=12000000,
                        help="hard limit for old samples missing hard_bps")
    args = parser.parse_args()
    columns = COLUMNS + (("replay_reason", "replay_bps") if args.controller else ())
    writer = csv.DictWriter(sys.stdout, fieldnames=columns, lineterminator="\n")
    writer.writeheader()
    counts = dict(baseline=0, idle=0, active=0)
    try:
        rows = replay(records(args.input))
        if args.controller:
            rows = decisions(list(rows), args.controller.resolve(), args.hard_bps)
        for row in rows:
            counts[row["state"]] += 1
            if args.expect_limit_bps is not None and row["state"] == "active":
                validate_limit(row, args.expect_limit_bps)
            writer.writerow(row)
        if not counts["active"] and (not counts["idle"] or args.expect_limit_bps is not None):
            raise ValueError("insufficient video intervals for this check")
    except (OSError, ValueError, zipfile.BadZipFile, RuntimeError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    print(" ".join(f"{key}={count}" for key, count in counts.items()), file=sys.stderr)


if __name__ == "__main__":
    main()
