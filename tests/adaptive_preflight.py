"""Audit H.264 relay preflights with pinned clients, independently of release gates."""
import argparse
import hashlib
import json
from math import ceil
from pathlib import Path
import subprocess
import sys

from field_results import unique
import replay_video as video
from session_report import summary
from video_recovery import analyze


CONTROLS = ["default", "off", "observe", "on"]
ABBA = ["default", "on", "on", "default"]
V1 = ["off", "observe", *ABBA]
FIXED = 5500000
HARD = 12000000


def check_session(events, mode, digest):
    if mode not in CONTROLS:
        raise ValueError("unexpected policy")
    if [e["event"] for e in events] != ["start", "passed", "complete"]:
        raise ValueError("need one complete session per report")
    start, result, _ = events
    versions = start["versions"]
    binaries = [digest, digest] if isinstance(digest, str) else list(digest)
    if (start["binaries"] != binaries or not versions["host"]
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


def calibrate(clock, viewer, begin, end, max_error_us, max_drift_ppm):
    """Map Viewer monotonic time to Host elapsed time between two-way probes."""
    if not 0 < max_error_us < 25000 or not 0 < max_drift_ppm < 1000000:
        raise ValueError("declare clock bounds below half a tick and one second per second")
    anchors = []
    drift = []
    for h0, v1, v2, h3 in clock:
        if (any(type(t) is not int for t in (h0, v1, v2, h3)) or v1 > v2
                or h3 - h0 < v2 - v1 or
                (anchors and (h0 <= last_host or v1 <= last_viewer))):
            raise ValueError("invalid or overlapping clock probes")
        last_host, last_viewer = h3, v2
        # Half the round trip after subtracting the responder's processing time.
        error = (h3 - h0 - (v2 - v1) + 1) // 2
        if error > max_error_us:
            raise ValueError("clock uncertainty exceeds declared bound")
        host, local = (h0 + h3) // 2, (v1 + v2) // 2
        if anchors:
            prev, reference, _ = anchors[-1]
            span = local - prev
            ppm = 1000000 * ((host - reference) - span) / span
            if abs(ppm) > max_drift_ppm:
                raise ValueError("clock drift exceeds declared bound")
            drift.append(ppm)
        anchors.append((local, host, error))
    if len(anchors) < 2 or anchors[0][1] > begin or anchors[-1][1] < end:
        raise ValueError("clock probes must bracket all stages")
    aligned = []
    segment = 0
    for frame, stamp in viewer:
        if type(stamp) is not int or not anchors[0][0] <= stamp <= anchors[-1][0]:
            raise ValueError("Viewer sample outside clock calibration")
        while stamp > anchors[segment + 1][0]:
            segment += 1
        a, h, _ = anchors[segment]
        b, k, _ = anchors[segment + 1]
        aligned.append((frame, h + round((stamp - a) * (k - h) / (b - a))))
    return aligned, dict(host_minus_viewer_us=[h - v for v, h, _ in anchors],
                         drift_ppm=drift, error_us=max(e for _, _, e in anchors))


def check_stages(rows, timeline, bounds):
    limits = timeline["limits"]
    times = [stamp for stamp, _ in limits] + [timeline["end_us"]]
    viewer, calibration = calibrate(timeline["clock"], timeline["viewer"], times[0], times[-1],
                                    *bounds)
    source = timeline["source"]
    if not source or not viewer:
        raise ValueError("missing video timeline")
    # A single pass over the full span also checks for gaps or frame reversal
    # straddling a boundary. Repeated Viewer IDs are legitimate freezes.
    frame_age(source, viewer, times[0], times[-1])
    if (source[0][1] > times[0] or source[-1][1] < times[-1] - 75000 or
            any(b != a + 1 for (a, _), (b, _) in zip(source, source[1:]))):
        raise ValueError("incomplete source frame log")
    generated = dict(source)
    if any(generated[f] > t - calibration["error_us"] for f, t in viewer
           if times[0] <= t < times[-1]):
        raise ValueError("screen frame order uncertain after clock correction")
    stages = []
    for index, ((begin, rate), end) in enumerate(zip(limits, times[1:], strict=True), 1):
        samples = [r for r in rows if begin <= r["elapsed_ms"] * 1000 < end]
        if (not samples or samples[0]["elapsed_ms"] * 1000 - begin > 2000000
                or end - samples[-1]["elapsed_ms"] * 1000 > 2000000
                or not any(r.get("primary_bytes") and r.get("encoded_frames")
                           and r.get("encoder_request_bps") for r in samples)):
            raise ValueError(f"stage {index}: incomplete Host evidence")
        age = frame_age(source, viewer, begin, end)
        fresh = {f for f, t in viewer if begin <= t < end and generated[f] >= begin}
        stages.append(dict(stage=index, kbps=rate, host_samples=len(samples),
                           distinct_new_frames=len(fresh), **age))
    return viewer, dict(calibration=calibration, stages=stages)


def v1_status(sessions):
    if [s["mode"] for s in sessions] != V1:
        raise ValueError("need off and observe controls followed by ABBA")
    incomplete = False
    for s in sessions[2:]:
        if not s["stages"][1]["distinct_new_frames"] or not s["stages"][-1]["distinct_new_frames"]:
            return "playback_not_recovered"
        if s["mode"] != "on":
            continue
        recovery = s["recovery"]
        if recovery["status"] == "not_recovered":
            return "not_recovered"
        if not s["cuts_in_stage"] or recovery["status"] != "recovered":
            incomplete = True
        elif recovery["primary_85_ms"] is None:
            return "primary_not_recovered"
    return "insufficient_drop" if incomplete else "ready_for_v2"


def measure(rows, mode, timeline, bounds=None):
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
    details = {}
    if bounds is not None:
        viewer, details = check_stages(rows, timeline, bounds)
    if (not source or source[0][1] > drop or source[-1][1] < restore
            or not viewer or viewer[0][1] >= drop or viewer[-1][1] < restore):
        raise ValueError("missing frame evidence around stage boundaries")
    if any(not 25000 < tb - ta < 75000 for (_, ta), (_, tb) in zip(viewer, viewer[1:])
           if ta < restore and tb >= drop):
        raise ValueError("irregular sampling at stage boundary")
    if bounds is None:
        result = frame_age(source, viewer, drop, restore)
    else:
        result = details
        for key in ("screen_samples", "age_p95_ms"):
            result[key] = details["stages"][2][key]
    if mode == "on":
        low_ms, high_ms = (ceil(t / 1000) for t in (drop, restore))
        result["recovery"] = analyze(rows, low_ms, high_ms)
        result["cuts_in_stage"] = sum(
            low_ms <= b["elapsed_ms"] < high_ms and b["applied_bps"] < a["applied_bps"]
            for a, b in zip(rows, rows[1:]))
    return result


def audit(reports, modes, digest, controller, bounds=None):
    if modes == V1 and (not bounds or not isinstance(digest, tuple) or len(set(digest)) != 2):
        raise ValueError("need distinct Host and Viewer binaries and declared clock bounds")
    sessions = []
    traces = set()
    identity = schedule = None
    if len(reports) != len(modes) or len({p.resolve() for p in reports}) != len(modes):
        raise ValueError("need separate reports for all sessions")
    for index, (path, mode) in enumerate(zip(reports, modes, strict=True)):
        events = [json.loads(line, object_pairs_hook=unique) for line in path.read_text().splitlines()]
        result = check_session(events, mode, digest)
        start = events[0]
        if Path(result["tag"]).name != result["tag"] or not result["tag"]:
            raise ValueError("invalid sample name")
        trace = path.with_suffix("") / (result["tag"] + ".jsonl")
        trace_hash = hashlib.sha256(trace.read_bytes()).hexdigest()
        if trace_hash in traces:
            raise ValueError("duplicate Host trace")
        traces.add(trace_hash)
        rows = check_samples(list(video.records(trace)), result, controller)
        if abs(rows[-1]["elapsed_ms"] - start["duration"] * 1000) > 2000:
            raise ValueError("Host trace does not cover session")
        current = (start["versions"]["host"], result["backend"], result["encoder_path"],
                   rows[0]["width"], rows[0]["height"])
        if modes == V1 and (start["baseline"] != "159"
                            or start["platforms"] != {"host": "mac-x64", "viewer": "win-x64"}
                            or result["backend"] != "hardware" or result["encoder_path"] not in ("vea", "native")
                            or current[-2:] != (3840, 2160) or result.get("fallback")):
            raise ValueError("expected 159 Intel Mac 4K hardware encoder and Windows Viewer")
        if identity is not None and identity != current:
            raise ValueError("inconsistent sessions")
        identity = current
        settings = (start["duration"], start["relay_kbps"])
        session = dict(mode=mode, host_samples=len(rows), backend=result["backend"],
                       suggested_cuts=result["cuts"],
                       min_limit_bps=min(r["limit_bps"] for r in rows))
        if modes == ABBA or (modes == V1 and index >= 2):
            timeline = json.loads(trace.with_suffix(".timeline.json").read_text(), object_pairs_hook=unique)
            if modes == V1 and (timeline["binaries"] != list(digest) or
                                timeline["decoder_backend"] != "D3D11" or
                                timeline["foreground"] is not True):
                raise ValueError("unverified Viewer path, foreground or package")
            if (timeline["samples_sha256"] != trace_hash or timeline["decoder_codec"] != "H264"
                    or not timeline["decoder_backend"] or not timeline["renderer"]):
                raise ValueError("missing or mismatched Viewer evidence")
            settings += (timeline["decoder_backend"], timeline["renderer"])
            session.update(decoder=timeline["decoder_backend"], renderer=timeline["renderer"])
            session.update(measure(rows, mode, timeline, bounds))
        if modes != V1 or index >= 2:
            if schedule is not None and schedule != settings:
                raise ValueError("inconsistent duration, relay or Viewer settings")
            schedule = settings
        sessions.append(session)
    return sessions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, help="same executable on both endpoints")
    parser.add_argument("--host-client", type=Path)
    parser.add_argument("--viewer-client", type=Path)
    parser.add_argument("--max-error-us", type=int)
    parser.add_argument("--max-drift-ppm", type=int)
    parser.add_argument("--controller", type=Path, required=True)
    parser.add_argument("--series", choices=("controls", "abba", "v1"), required=True)
    parser.add_argument("reports", type=Path, nargs="+",
                        help="v1: off observe default on on default. Other series take four reports.")
    args = parser.parse_args()
    try:
        modes = {"controls": CONTROLS, "abba": ABBA, "v1": V1}[args.series]
        cross = (args.host_client, args.viewer_client, args.max_error_us, args.max_drift_ppm)
        bounds = None
        if modes == V1:
            if args.client or not all(cross):
                parser.error("v1 needs --host-client, --viewer-client, --max-error-us and --max-drift-ppm")
            digest = tuple(hashlib.sha256(p.read_bytes()).hexdigest() for p in cross[:2])
            bounds = cross[2:]
        else:
            if not args.client or any(v is not None for v in cross):
                parser.error("controls and abba require --client only")
            digest = hashlib.sha256(args.client.read_bytes()).hexdigest()
        sessions = audit(args.reports, modes, digest, args.controller, bounds)
    except (OSError, KeyError, TypeError, ValueError, IndexError, OverflowError,
            subprocess.SubprocessError) as exc:
        parser.error(str(exc))
    report = dict(sha256=digest, sessions=sessions)
    if modes in (ABBA, V1):
        report["on_sessions_with_cut"] = sum(s.get("cuts_in_stage", 0) > 0 for s in sessions)
    if modes == V1:
        report.update(status=v1_status(sessions), max_error_us=bounds[0], max_drift_ppm=bounds[1],
                      sha256=dict(zip(("host", "viewer"), digest)))
    print(json.dumps(report, indent=2))
    if modes == V1 and report["status"] != "ready_for_v2":
        return 2 if report["status"] == "insufficient_drop" else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
