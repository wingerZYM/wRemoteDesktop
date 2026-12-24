"""Read one fixed-cap cross-machine ALR interval trial. Do not issue a V1 verdict."""
import argparse
from collections import Counter
import json
from math import ceil
from pathlib import Path
import re
from statistics import mean, median_low

import adaptive_preflight as audit
import v1_capture as capture
import video_recovery


BOUNDS = (5000, 200)
CAUSE = ("loss_increasing", "loss_limited", "delay_based", "delay_changing", "high_rtt")
FIELDS = dict(arm=1, period=1, cluster=6, alr=1, periodic=4, sent=3, feedback=2, bwe=7,
              viewport=4)


def fixed(samples, timeline, summary, *, sender_only=False):
    if not sender_only:
        capture.require_4k(samples, summary)
        if summary["renderer"] != "D3D11":
            raise ValueError("require D3D11 presentation")
    if (summary["mode"] != "default"
            or not samples or any((s["width"], s["height"]) != (3840, 2160) for s in samples)
            or set(summary["ice"]) != {"host", "viewer"}
            or any(tuple(x) != ("relay", "relay", "tcp") for x in summary["ice"].values())):
        raise ValueError("require fixed 4K TURN/TCP")
    for row in samples:
        audit.video.validate_limit(row, audit.FIXED)
        audit.video.validate_mode(row, "off")
    active = [x for x in samples if x["elapsed_ms"] * 1000 < timeline["end_us"]]
    if not active:
        raise ValueError("no motion samples")
    info = dict(mode="default", samples=len(active), epoch=active[0]["route_epoch"],
                backend="hardware", encoder_path="vea", cuts=0, raises=0)
    rows = audit.check_samples(active, info, None)
    if sender_only:
        times = [t for t, _ in timeline["limits"]] + [timeline["end_us"]]
        if (abs(times[0] - rows[0]["elapsed_ms"] * 1000) > 2000000
                or times[-1] - rows[-1]["elapsed_ms"] * 1000 > 2000000
                or [rate for _, rate in timeline["limits"]] != [20000, 7200, 3000, 10000, 20000]
                or any(b - a < 45000000 or not any(
                    a <= r["elapsed_ms"] * 1000 < b and r.get("primary_bytes")
                    and r.get("encoded_frames") and r.get("encoder_request_bps") for r in rows)
                       for a, b in zip(times, times[1:]))):
            raise ValueError("missing sender stage or invalid schedule")
        result = {"scope": "sender_only"}
    else:
        result = audit.measure(rows, "default", timeline, BOUNDS)
        result["scope"] = "end_to_end"
    drop, restore = (ceil(t / 1000) for t, _ in timeline["limits"][2:4])
    before = [r for r in rows if r["elapsed_ms"] < drop]
    after = [r for r in rows if r["elapsed_ms"] >= restore]
    baseline = video_recovery.window(before, len(before))
    if not baseline or not after or any(not s["distinct_new_frames"] for s in result.get("stages", [])):
        raise ValueError("missing motion or baseline")
    windows = [(row["elapsed_ms"] - restore, video_recovery.window(after, i+1, earliest=restore))
               for i, row in enumerate(after)]
    valid = [(t, v) for t, v in windows if v is not None]
    if not valid:
        raise ValueError("no full primary window")
    complete = [r for r in after if r["elapsed_ms"] - r["sample_ms"] >= restore]
    result["recovery"] = {
        "reference_bps": baseline,
        "primary_85_ms": next((t for t, v in valid if v >= .85 * baseline), None),
        "best_bps": max(v for _, v in valid),
        "final_bps": valid[-1][1],
        "final_fraction": round(valid[-1][1] / baseline, 4),
        "mean_primary_bps": round(8000 * sum(r["primary_bytes"] for r in complete)
                                  / sum(r["sample_ms"] for r in complete)),
        "samples": len(complete),
        "retry_bytes": sum(r["retry_bytes"] for r in complete),
        **{k: round(mean(r[k] for r in complete))
           for k in ("available_bps", "requested_video_bps", "adjusted_video_bps", "encoder_request_bps")},
    }
    return result


def signals(events, begin, end):
    # Group by cluster creation time; keep its later replies even at a boundary.
    span = [(t, k, a) for t, k, a in events if begin <= t < end]
    last, in_alr, duration = begin, False, 0
    for t, key, args in events:
        if t >= end:
            break
        if key == "alr":
            if in_alr:
                duration += max(0, t - last)
            last, in_alr = max(begin, t), bool(args[0])
    if in_alr:
        duration += end - last
    groups = {v[0]: (t, v[1]) for t, k, v in span if k == "cluster"}
    # Process() can retry a blocked request at every tick. Count these checks
    # separately from new cluster IDs. Other types of probes also create IDs.
    checks = [v for _, k, v in span if k == "periodic" and v[0]]
    sent, reply, rates = Counter(), Counter(), {}
    for _, k, a in events:
        if k in ("sent", "feedback") and a[0] in groups:
            (sent if k == "sent" else reply)[a[0]] += 1
            if k == "feedback" and a[1] > 0:
                rates[a[0]] = a[1]
    bwe = [a for _, k, a in span if k == "bwe"]
    used = [t for t, k, a in span if k == "bwe" and a[3]]
    ack = [v[1] for v in bwe if v[1] >= 0]
    padding = [(v[0], v[1]) for _, k, v in span if k == "sent" and v[2]]
    total_padding = sum(size for _, size in padding)
    probe_padding = sum(size for cluster, size in padding if cluster >= 0)
    if (any(v[5] not in range(len(CAUSE)) for v in bwe)
            or any(v[1] not in range(len(CAUSE)) for v in checks)):
        raise ValueError("unknown limitation")
    return dict(
        clusters=len(groups), sent_clusters=len(sent), feedback_clusters=len(reply),
        valid_clusters=len(rates), used_feedback=len(used),
        first_used_ms=round((used[0] - begin) / 1000) if used else None,
        starts_ms=[round((t-begin)/1000) for t, _ in groups.values()],
        probes=[dict(id=n, target_bps=target, sent=sent[n], feedback=reply[n],
                     last_valid_bps=rates.get(n)) for n, (_, target) in groups.items()],
        ack_bps=round(mean(ack)) if ack else None,
        feedback_count=len(bwe), in_alr=sum(v[0] for v in bwe),
        limited_by=Counter(CAUSE[v[5]] for v in bwe),
        alr_ms=round(duration / 1000),
        due_checks=Counter(CAUSE[v[1]] for v in checks),
        alr_cluster_ids=sorted({v[3] for v in checks if v[3] in groups}),
        alr_events=sum(k == "alr" for _, k, _ in span),
        padding_packets=len(padding), padding_bytes=total_padding,
        probe_padding_bytes=probe_padding, other_padding_bytes=total_padding - probe_padding,
        padding_bps=round(8000000 * total_padding / (end - begin)),
    )


def probe_trace(host, origin, expected):
    events = sorted((t-origin, key, args) for kind, t, key, *args in
                    (r for r in host if r[0] == "probe"))
    if (expected not in (5, 30) or any(r[0] == "probe-error" for r in host)
            or any(len(args) != FIELDS.get(key) or any(type(v) is not int for v in args)
                   for _, key, args in events)
            or {v[0] for _, k, v in events if k == "arm"} != {int(expected == 5)}
            or {v[0] for _, k, v in events if k == "period"} != {expected*1000}):
        raise ValueError("unverified arm or native probe interval")
    clusters = [a[0] for _, k, a in events if k == "cluster"]
    if (len(clusters) != len(set(clusters)) or not clusters
            or any(v[0] not in (0, 1) for _, k, v in events if k == "alr")
            or any(v[1] <= 0 or v[2] not in (0, 1) for _, k, v in events if k == "sent")
            or any(v[3] != -1 and v[3] not in clusters for _, k, v in events if k == "periodic")
            or not any(k == "bwe" for _, k, _ in events)
            or not any(k == "sent" for _, k, _ in events)):
        raise ValueError("incomplete or ambiguous probe tracing")
    return events


def sender_trace(directory, host):
    """Guest may lack hardware decode. Never infer screen age or export V1 data."""
    def load(name):
        return [json.loads(x, object_pairs_hook=capture.unique)
                for x in (directory / name).read_text().splitlines()]
    trial, = load("trial.json")
    viewer = load("viewer.jsonl")
    paths = set()
    first = []
    for msg in capture.events(viewer):
        if msg.startswith("FIRST_FRAME "):
            first.append(msg.split()[1])
        if first and msg.startswith("DIAG "):
            diag = json.loads(msg[5:], object_pairs_hook=capture.unique)
            paths.add((diag["decoder_codec"], diag["decoder_backend"], diag["renderer"]))
    windows = [r[1:] for r in viewer if r[0] == "window"]
    if (first != ["3840x2160"] or len(paths) != 1 or ["exit", 0] not in viewer
            or len(windows) != 1 or windows[0] not in ([3840, 2160, True], [896, 504, True])):
        raise ValueError("missing guest Viewer evidence")
    codec, backend, renderer = paths.pop()
    if codec != "H264" or not backend or not renderer:
        raise ValueError("unexpected guest decoder")
    samples = list(audit.video.parse((msg + "\n").encode() for msg in capture.events(host)))
    origin = sample_origin(host, samples)
    _, relay = capture.clocks(load("clock.jsonl"), origin)
    rates = [tuple(map(int, x.split(","))) for x in (directory / "limits.csv").read_text().splitlines()]
    stamps = [t * 1000 for t, _ in rates]
    if not rates or any(a >= b for a, b in zip(stamps, stamps[1:])):
        raise ValueError("missing or unordered effective rate changes")
    times, stats = capture.relay_times(relay, [trial["begin"], *stamps, trial["end"]], BOUNDS)
    limits = [[t, rate] for t, (_, rate) in zip(times[1:-1], rates, strict=True)]
    limits[0][0] = max(times[:2])
    source = [(n, t-origin) for key, t, n in (r for r in host if r[0] == "source")]
    if (not source or source[0][1] > limits[0][0] or source[-1][1] < times[-1] - 75000
            or any(m != n+1 or t >= u for (n, t), (m, u) in zip(source, source[1:]))):
        raise ValueError("incomplete motion source")
    timeline = dict(binaries=trial["binaries"], source=source, limits=limits, end_us=times[-1])
    summary = dict(mode=trial["mode"], relay_clock=stats, limits=limits, host_samples=len(samples),
                   window=windows[0][:2], first_frame=first[0],
                   decoder_codec=codec, decoder_backend=backend, renderer=renderer,
                   ice=dict(host=capture.route(capture.events(host)), viewer=capture.route(capture.events(viewer))))
    return samples, timeline, summary


def sample_origin(host, samples):
    timestamps = [r[1] for r in host if r[0] == "event" and r[2].startswith("VIDEO_SAMPLE ")]
    epochs = [t - r["elapsed_ms"]*1000 for t, r in zip(timestamps, samples, strict=True)]
    origin = median_low(epochs)
    if max(abs(t - origin) for t in epochs) > BOUNDS[0]:
        raise ValueError("unstable Host sample epoch")
    return origin


def verify_relay_limits(messages):
    # Initial policy is different before gathering has selected a relay.
    # Check writes as well as 1 Hz samples to catch a brief change in between.
    seen = set()
    for msg in messages:
        if msg.startswith(("VIDEO_LIMIT ", "VIDEO_SENDER_LIMIT ")):
            kind, *parts = msg.split()
            fields = dict(part.split("=", 1) for part in parts)
            if kind == "VIDEO_LIMIT" and fields.get("relay") == "0" and not seen:
                continue
            if (fields.get("max") != str(audit.FIXED) or fields.get("ok") != "1"
                    or kind == "VIDEO_LIMIT" and fields.get("transport") != "tcp"):
                raise ValueError("unexpected relay limit write")
            seen.add(kind)
    if seen != {"VIDEO_LIMIT", "VIDEO_SENDER_LIMIT"}:
        raise ValueError("missing fixed limit writes")


def read(directory, expected, binaries, *, sender_only=False):
    host = [json.loads(x, object_pairs_hook=capture.unique)
            for x in (directory / "host.jsonl").read_text().splitlines()]
    verify_relay_limits(capture.events(host))
    if sender_only:
        samples, timeline, summary = sender_trace(directory, host)
    else:
        samples, _, timeline, summary = capture.read(directory, BOUNDS)
    if (timeline["binaries"] != list(binaries) or len(binaries) != 2 or len(set(binaries)) != 2
            or not all(re.fullmatch("[0-9a-f]{64}", v) for v in binaries)):
        raise ValueError("unexpected clients")
    result = fixed(samples, timeline, summary, sender_only=sender_only)
    origin = sample_origin(host, samples)
    events = probe_trace(host, origin, expected)
    requests = [v for _, k, v in events if k == "viewport"]
    if requests:
        if not sender_only or any(v[2:] != [3840, 2160] for v in requests):
            raise ValueError("synthetic viewport only valid for 4K sender measurements")
        summary["synthetic_viewport"] = [3840, 2160]
        summary["actual_requests"] = [v[:2] for v in requests]
    elif summary["window"] != [3840, 2160]:
        raise ValueError("missing 4K viewport evidence")
    idle, = [row[1] - origin + 5000000 for row in host if row[0] == "idle"]
    end = timeline["end_us"]
    if not (idle-5000000 >= end and samples[-1]["elapsed_ms"]*1000 >= idle+60000000
            and timeline["source"][-1][1] < idle and ["allow", "0"] in host):
        raise ValueError("missing complete still tail or consent")
    drop, restore = (t for t, _ in timeline["limits"][2:4])
    result.update(period_s=expected, capture=summary, idle_start_us=idle,
                  low=signals(events, drop, restore), restored=signals(events, restore, end),
                  idle=signals(events, idle, idle+60000000))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--interval", type=int, required=True, choices=(5, 30))
    parser.add_argument("--sender-only", action="store_true", help="no Viewer timing or V1 decision")
    parser.add_argument("--sha256", nargs=2, required=True, metavar=("HOST", "VIEWER"))
    args = parser.parse_args()
    print(json.dumps(read(args.directory, args.interval, args.sha256,
                          sender_only=args.sender_only), indent=2))
