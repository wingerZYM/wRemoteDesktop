"""Audit a same-package H.264 relay preflight, independently of release gates."""
import argparse
import hashlib
import json
from math import ceil
from pathlib import Path
import subprocess

import replay_video as video
from session_report import summary
from video_recovery import analyze


CONTROLS = ["default", "off", "observe", "on"]
ABBA = ["default", "on", "on", "default"]
FIXED = 5500000
HARD = 12000000


def check_session(events, mode, digest):
    if mode not in CONTROLS:
        raise ValueError("unexpected policy")
    if [e["event"] for e in events] != ["start", "passed", "complete"]:
        raise ValueError("need one complete session per report")
    start, result, _ = events
    versions = start["versions"]
    if (start["binaries"] != [digest, digest] or not versions["host"]
            or versions["host"] != versions["viewer"]):
        raise ValueError("package or version mismatch")
    if (start["rounds"] != 1 or start["modes"] != [mode] or result["mode"] != mode
            or start["transport"] != "tcp" or start["prefer_codec"] != "h264"
            or start["limit_kbps"] * 1000 != HARD or start["interrupt"]
            or start["receive_mbps"] or start["override_receive_mbps"]
            or start["expect_ignored_limit"] or start["legacy_signaling_version"]
            or start["h264_only"] or result["codec"] != "H264"
            or result["first_limit"] != FIXED or not summary(events)["complete"]):
        raise ValueError("unexpected mode, settings, ICE or session result")
    return result


def check_samples(samples, result, controller):
    mode = result["mode"]
    rows = list(video.replay(samples))
    if (len(rows) != result["samples"] or len(rows) != len(samples)
            or len(rows) < 2 or not 0 < rows[0]["elapsed_ms"] <= 2000
            or "sample_ms" in rows[0] or not any(r.get("encoded_frames") for r in rows)
            or any(r["state"] == "baseline" or not 500 <= r["sample_ms"] <= 2000
                   or any(k not in r for k in video.TIMING) for r in rows[1:])):
        raise ValueError("incomplete or discontinuous Host samples")
    for row in rows:
        for field in ("pair_rtt_ms", "available_bps"):
            if field not in row:
                raise ValueError(f'missing {field} at {row["elapsed_ms"]} ms')
        if (not row["width"] or not row["height"] or row["start_bps"]
                or row["streams"] != 1 or row["route_epoch"] != result["epoch"]
                or row["route"] != "relay" or row["transport"] != "tcp"
                or row["encoder_codec"] != "H264" or row["encoder_backend"] != result["backend"]
                or row.get("encoder_path") != result["encoder_path"]
                or (row["width"], row["height"]) != (rows[0]["width"], rows[0]["height"])
                or row.get("feedback_sequence") or row.get("device_reason")
                or row.get("capture_moving") or row.get("refined_frames")
                or row.get("h264_refine_sent")):
            raise ValueError("route, encoder or experiment changed")
        if mode in ("default", "off"):
            video.validate_mode(row, "off")
            video.validate_limit(row, FIXED)
            if any(k in row for k in ("applied_bps", "applied_ok", "adapt_reason", "hard_bps")):
                raise ValueError("adaptive state on fixed policy")
            continue
        video.validate_mode(row, mode)
        if (row.get("adaptive_mode") != mode or row.get("hard_bps") != HARD
                or any(k not in row for k in ("encoder_moving", "capture_moving", "adapt_reason"))
                or row["initial_bps"] != FIXED or not row["adaptive_epoch"]
                or row["adaptive_epoch"] != rows[0]["adaptive_epoch"]
                or (mode == "on" and row["proposed_bps"] != row["applied_bps"])):
            raise ValueError("adaptive epoch, budget or application mismatch")
    if mode in ("observe", "on"):
        for row in video.decisions(rows, controller, HARD):
            video.check_decision(row)
    cuts = sum(r.get("adapt_reason") in ("congested", "severe") for r in rows)
    raises = sum(r.get("adapt_reason") == "raise" for r in rows)
    if (cuts, raises) != (result["cuts"], result["raises"]):
        raise ValueError("decision counts do not match report")
    return rows


def frame_age(source, viewer, begin, end):
    """All timestamps are microseconds on one clock. Count frozen frames too."""
    if end <= begin:
        raise ValueError("empty measurement window")
    generated = {}
    previous = None
    for frame, stamp in source:
        if (type(frame) is not int or type(stamp) is not int or frame <= 0
                or (previous and (frame <= previous or stamp <= generated[previous]))):
            raise ValueError("invalid source sequence")
        generated[frame] = stamp
        previous = frame
    # A 50 ms sampler can drift slightly across an effective rate boundary.
    # Reject missing ticks and burst catch-up rather than interpolating either.
    ages = []
    previous_time = last_time = last_frame = None
    for frame, stamp in viewer:
        if type(stamp) is not int or (previous_time is not None and stamp <= previous_time):
            raise ValueError("unordered Viewer samples")
        previous_time = stamp
        if not begin <= stamp < end:
            continue
        if (type(frame) is not int or frame not in generated or generated[frame] > stamp
                or (last_frame is not None and frame < last_frame)):
            raise ValueError("unmatched, future or reversed screen frame")
        if ((not ages and stamp - begin > 55000)
                or (ages and not 25000 < stamp - last_time < 75000)):
            raise ValueError("missing or irregular Viewer sample")
        ages.append(stamp - generated[frame])
        last_frame, last_time = frame, stamp
    if (not ages or end - last_time > 55000
            or abs(len(ages) * 50000 - (end - begin)) > 55000):
        raise ValueError("incomplete Viewer coverage")
    return dict(screen_samples=len(ages), age_p95_ms=sorted(ages)[ceil(.95 * len(ages)) - 1] / 1000)


def measure(rows, mode, timeline):
    # The relay reports effective times, not the requested schedule. Use the
    # same half-open intervals for screen age and sender decision timestamps.
    limits = timeline["limits"]
    if [rate for _, rate in limits] != [20000, 7200, 3000, 10000, 20000]:
        raise ValueError("unexpected relay schedule")
    times = [t for t, _ in limits] + [timeline["end_us"]]
    if (any(type(t) is not int for t in times)
            or any(b - a < 45000000 for a, b in zip(times, times[1:]))
            or abs(times[0] - rows[0]["elapsed_ms"] * 1000) > 2000000
            or abs(times[-1] - rows[-1]["elapsed_ms"] * 1000) > 2000000):
        raise ValueError("short stage or incomplete Host coverage")
    drop, restore = times[2:4]
    source, viewer = timeline["source"], timeline["viewer"]
    if (not source or source[0][1] > drop or source[-1][1] < restore
            or not viewer or viewer[0][1] >= drop or viewer[-1][1] < restore):
        raise ValueError("missing frame evidence around stage boundaries")
    if any(not 25000 < tb - ta < 75000 for (_, ta), (_, tb) in zip(viewer, viewer[1:])
           if ta < restore and tb >= drop):
        raise ValueError("irregular sampling at stage boundary")
    result = frame_age(source, viewer, drop, restore)
    if mode == "on":
        low_ms, high_ms = (ceil(t / 1000) for t in (drop, restore))
        result["recovery"] = analyze(rows, low_ms, high_ms)
        result["cuts_in_stage"] = sum(
            low_ms <= b["elapsed_ms"] < high_ms and b["applied_bps"] < a["applied_bps"]
            for a, b in zip(rows, rows[1:]))
    return result


def audit(reports, modes, digest, controller):
    sessions = []
    traces = set()
    identity = None
    if len(reports) != len(modes) or len({p.resolve() for p in reports}) != len(modes):
        raise ValueError("need separate reports for all sessions")
    for path, mode in zip(reports, modes, strict=True):
        events = [json.loads(line) for line in path.read_text().splitlines()]
        result = check_session(events, mode, digest)
        start = events[0]
        trace = path.with_suffix("") / (result["tag"] + ".jsonl")
        trace_hash = hashlib.sha256(trace.read_bytes()).hexdigest()
        if trace_hash in traces:
            raise ValueError("duplicate Host trace")
        traces.add(trace_hash)
        rows = check_samples(list(video.records(trace)), result, controller)
        if abs(rows[-1]["elapsed_ms"] - start["duration"] * 1000) > 2000:
            raise ValueError("Host trace does not cover session")
        current = (start["versions"]["host"], start["duration"], start["relay_kbps"],
                   result["backend"], result["encoder_path"], rows[0]["width"], rows[0]["height"])
        session = dict(mode=mode, host_samples=len(rows), backend=result["backend"],
                       suggested_cuts=result["cuts"],
                       min_limit_bps=min(r["limit_bps"] for r in rows))
        if modes == ABBA:
            timeline = json.loads(trace.with_suffix(".timeline.json").read_text())
            if (timeline["samples_sha256"] != trace_hash or timeline["decoder_codec"] != "H264"
                    or not timeline["decoder_backend"] or not timeline["renderer"]):
                raise ValueError("missing or mismatched Viewer evidence")
            current += (timeline["decoder_backend"], timeline["renderer"])
            session.update(decoder=timeline["decoder_backend"], renderer=timeline["renderer"])
            session.update(measure(rows, mode, timeline))
        if identity is not None and identity != current:
            raise ValueError("inconsistent sessions")
        identity = current
        sessions.append(session)
    return sessions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, required=True)
    parser.add_argument("--controller", type=Path, required=True)
    parser.add_argument("--series", choices=("controls", "abba"), required=True)
    parser.add_argument("reports", type=Path, nargs=4)
    args = parser.parse_args()
    try:
        digest = hashlib.sha256(args.client.read_bytes()).hexdigest()
        modes = ABBA if args.series == "abba" else CONTROLS
        sessions = audit(args.reports, modes, digest, args.controller)
    except (OSError, KeyError, TypeError, ValueError, IndexError, subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    report = dict(sha256=digest, sessions=sessions)
    if modes == ABBA:
        report["on_sessions_with_cut"] = sum(s.get("cuts_in_stage", 0) > 0 for s in sessions)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
