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
    "adaptive_mode": {"on", "fixed", "observe"},
    "route": {"direct", "relay"},
    "ice_local": {"host", "srflx", "prflx", "relay"},
    "ice_remote": {"host", "srflx", "prflx", "relay"},
    "ice_resolved_remote": {"host", "srflx", "relay"},
    "transport": {"tcp", "tls", "udp"},
    "encoder_codec": {"AV1", "H264", "VP8", "VP9"},
    "encoder_backend": {"hardware", "software", "libaom", "OpenH264", "libvpx"},
    "encoder_path": {"vea", "native"},
}
EPOCH = ("route_epoch", "encoder_epoch", "streams")
BASE = ("elapsed_ms", *EPOCH)
METRICS = ("feedback_sequence", "feedback_stream", "feedback_ms", "visible", "quality",
           "complete_frames", "decode_input", "decoded_frames", "painted_frames",
           "decode_us", "paint_us", "decode_errors", "no_output", "decoder_fallbacks",
           "viewer_pli", "render_path", "target_fps", "scale_percent",
           "host_capture_us", "host_scale_us", "host_encode_us", "host_encoded_fps",
           "adaptive_write", "adaptive_epoch", "initial_bps", "hard_bps", "proposed_bps", "applied_bps",
           "applied_ok", "baseline_ms", "excess_ms", "retry_permille", "moving", "refined_frames",
           "encoder_moving", "capture_moving", "encoder_inputs", "encoder_changes",
           "extrapolated_frames", "h264_refine_allowed", "h264_refine_skipped",
           "h264_refine_sent", "h264_refine_rejected", "h264_refine_bytes",
           "h264_budget_skipped", "h264_budget_limited",
           "h264_recheck_requested", "h264_recheck_polled", "h264_recheck_allowed",
           "h264_stop_arm_ms", "h264_stop_input_ms",
           "h264_progress_key_bytes", "h264_reported_queue_bytes", "h264_input_queue_bytes",
           "h264_progress_age_ms", "h264_progress_candidate",
           "h264_history_key_bytes", "h264_qp46_bytes",
           "h264_history_used", "h264_first_delta_bytes", "h264_first_delta_qp",
           "source_previous_ms", "source_changed_ms", "source_quiet_ms",
           "ice_generation",
           "width", "height", "limit_bps", "limit_ok", "start_bps",
           "sender_limit_bps", "sender_ok", "sender_count", "sender_failures",
           "available_bps", "pair_rtt_ms", "requested_video_bps",
           "adjusted_video_bps", "encoder_request_bps", "vt_average_bps")
DELTAS = ("sample_ms", "encoded_bytes", "encoded_frames", "key_frames",
          "primary_bytes", "retry_bytes", "nack_delta", "pli_delta")
TIMING = ("rtp_packets_sent", "rtp_send_delay_us")
COLUMNS = (*BASE, "state", *ENUMS, *METRICS, *DELTAS, "encoded_bps",
           "primary_bps", "retry_bps", "retry_pct", *TIMING, "rtp_mean_delay_us")
LINE = re.compile(r"^(?:[0-9.]+\s+)?VIDEO_SAMPLE (.*)$")
LIMIT = re.compile(r"^(?:[0-9.]+\s+)?VIDEO_LIMIT relay=1 transport=(tcp|tls) "
                   r"min=\d+ start=\d+ max=([0-9]{1,9}) ok=1$")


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
    # Legacy Host logs may include several successful window updates before
    # sampling begins. Never import a limit from a prior route or a later tick.
    initial = None
    started = False
    for line_number, raw in enumerate(stream, 1):
        line = raw.decode("utf-8", "replace").strip()
        if not started and "VIDEO_LIMIT " in line:
            limit = LIMIT.fullmatch(line)
            if limit and 0 < int(limit[2]) <= 100000000:
                initial = min(initial or 5500000, int(limit[2]))
            elif re.match(r"^(?:[0-9.]+\s+)?VIDEO_LIMIT ", line):
                initial = None
        match = LINE.fullmatch(line)
        if not match and not line.startswith("{"):
            continue
        try:
            data = json.loads(match.group(1) if match else line)
            if not isinstance(data, dict) or data.get("schema") != 1:
                raise ValueError
            row = {}
            for key in (*BASE, *METRICS, *DELTAS, *TIMING):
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
            if "ice_generation" in row and not 0 < row["ice_generation"] <= 0xffffffff:
                raise ValueError
            if "initial_bps" in row and not 0 < row["initial_bps"] <= 100000000:
                raise ValueError
            if not all(key in row for key in BASE):
                raise ValueError
        except (TypeError, ValueError, RecursionError):
            raise ValueError(f"invalid video record on line {line_number}") from None
        if (not started and initial and row.get("transport") in ("tcp", "tls")
                and "adaptive_epoch" in row and "hard_bps" in row):
            row.setdefault("initial_bps", min(row["hard_bps"], initial))
        started = True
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
        # Timing is optional on older senders. Divide summed delay by all
        # packets, not by bytes or by the number of primary packets.
        row.pop("rtp_mean_delay_us", None)
        packets = row.get("rtp_packets_sent")
        delay = row.get("rtp_send_delay_us")
        if not valid or packets is None or delay is None or (not packets and delay):
            for key in TIMING:
                row.pop(key, None)
        elif packets:
            row["rtp_mean_delay_us"] = (delay + packets // 2) // packets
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
    if row.get("encoded_frames") and not 0 < row.get("encoder_request_bps", 0) <= limit:
        raise ValueError(f'encoder request outside budget at {row["elapsed_ms"]} ms')


def decisions(rows, binary, hard):
    """Replay the production controller. Older samples lack dirty rectangles."""
    lines = []
    previous = None
    for row in rows:
        epoch = row.get("adaptive_epoch", row["route_epoch"])
        bound = row.get("hard_bps", hard)
        if previous != epoch:
            bound = min(bound, row.get("initial_bps", bound))
        previous = epoch
        moving = row.get("moving", int(row.get("encoded_frames", 0) > 2))
        data = (row["elapsed_ms"], epoch, bound, row.get("pair_rtt_ms", -1),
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


def check_decision(row):
    if (row.get("adapt_reason") != row["replay_reason"] or
            row.get("proposed_bps") != row["replay_bps"]):
        raise ValueError(f'controller decision mismatch at {row["elapsed_ms"]} ms')


def validate_mode(row, mode):
    if mode == "off":
        if any(key in row for key in ("adaptive_mode", "adaptive_write", "adaptive_epoch", "proposed_bps")):
            raise ValueError("unexpected adaptive state while off")
        return
    if (row.get("adaptive_mode", mode) != mode or row.get("adaptive_write") != int(mode == "on")
            or row.get("applied_ok") != 1
            or not row.get("hard_bps") or not row.get("proposed_bps")):
        raise ValueError(f'missing or invalid {mode} state at {row["elapsed_ms"]} ms')
    if mode == "observe":
        expected = min(5500000, row["hard_bps"])
        if row.get("applied_bps") != expected:
            raise ValueError("observation changed applied limit")
        validate_limit(row, expected)
    elif not 0 < row.get("applied_bps", 0) <= row["hard_bps"]:
        raise ValueError("adaptive limit outside budget")
    else:
        validate_limit(row, row["applied_bps"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--expect-limit-bps", type=int,
                        help="check fixed PC, sender and encoder budgets on active intervals")
    parser.add_argument("--controller", type=Path, help="path to adaptive_video_test")
    parser.add_argument("--hard-bps", type=int, default=12000000,
                        help="hard limit for old samples missing hard_bps")
    parser.add_argument("--check-decisions", action="store_true",
                        help="require each recorded reason and proposal to match the controller")
    parser.add_argument("--expect-mode", choices=("off", "observe", "on"),
                        help="check the applied budget in a single-mode call")
    args = parser.parse_args()
    if args.check_decisions and not args.controller:
        parser.error("--check-decisions needs --controller")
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
            if args.check_decisions:
                check_decision(row)
            if args.expect_mode:
                validate_mode(row, args.expect_mode)
            writer.writerow(row)
        if not counts["active"] and (not counts["idle"] or args.expect_limit_bps is not None):
            raise ValueError("insufficient video intervals for this check")
    except (OSError, ValueError, zipfile.BadZipFile, RuntimeError, subprocess.SubprocessError) as error:
        parser.error(str(error))
    print(" ".join(f"{key}={count}" for key, count in counts.items()), file=sys.stderr)


if __name__ == "__main__":
    main()
