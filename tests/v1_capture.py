"""Join V1 endpoint logs and actual relay transitions, independently of policy replay."""
import argparse
import hashlib
import json
import re
from pathlib import Path
from statistics import median_low
import sys
import time

import adaptive_preflight as audit
from field_results import unique
import replay_video as video


def probe(host, viewer, now=lambda: time.monotonic_ns() // 1000):
    """Two-way exchange via the relay controller. Callbacks send and wait for a reply."""
    t0 = now()
    (h0,) = host("clock")
    t1 = now()
    v1, v2 = viewer("clock")
    t2 = now()
    (h3,) = host("done")
    t3 = now()
    return [h0, v1, v2, h3, t0, t1, t2, t3]


def clocks(groups, origin):
    """Select the shortest exchange per burst before looking at frame ages."""
    clock, relay = [], []
    for group in groups:
        for h, v, w, k, a, b, c, d in group:
            if (
                not a <= b <= c <= d
                or not 0 <= w - v <= k - h
                or any(type(i) is not int for i in (h, v, w, k, a, b, c, d))
            ):
                raise ValueError("invalid probe timestamps")
        h0, v1, v2, h3, *_ = min(group, key=lambda p: p[3] - p[0] - (p[2] - p[1]))
        clock.append([h0 - origin, v1, v2, h3 - origin])
        # The relay controller brackets each Host timestamp independently.
        samples = [(a, b, h) for h, _, _, _, a, b, _, _ in group]
        samples.extend((c, d, k) for _, _, _, k, _, _, c, d in group)
        a, b, h = min(samples, key=lambda p: p[1] - p[0])
        relay.append([a, h - origin, h - origin, b])
    if len(clock) < 2:
        raise ValueError("missing endpoint calibration")
    return clock, relay


def relay_times(probes, stamps, bounds):
    """Map relay CLOCK_MONOTONIC into the Host's sample epoch, without extrapolation."""
    _, stats = audit.calibrate(probes, [], probes[0][3], probes[-1][0], *bounds)
    # The relay initiated these probes. Invert the Host-to-relay map.
    stats["relay_minus_sample_us"] = stats.pop("host_minus_viewer_us")
    anchors = [((a + b) // 2, h) for a, h, _, b in probes]
    result = []
    for stamp in stamps:
        for (a, h), (b, k) in zip(anchors, anchors[1:]):
            if a <= stamp <= b:
                result.append(h + round((stamp - a) * (k - h) / (b - a)))
                break
        else:
            raise ValueError("relay time outside clock probes")
    return result, stats


def events(rows):
    return [row[2] for row in rows if row[0] == "event"]


def route(lines):
    selected = []
    for line in lines:
        if line.startswith("ICE_SELECTED "):
            info = dict(part.split("=", 1) for part in line.split()[1:])
            selected.append([info[k] for k in ("local", "remote", "transport")])
    if not selected or any(item != ["relay", "relay", "tcp"] for item in selected):
        raise ValueError("missing or unexpected relay route")
    return selected[0]


def viewer_path(viewer):
    windows = [row[1:] for row in viewer if row[0] == "window"]
    if (
        len(windows) != 1
        or windows[0][-1] is not True
        or any(row[0] == "lost-foreground" for row in viewer)
    ):
        raise ValueError("Viewer not in foreground throughout capture")
    path = set()
    first = None
    for line in events(viewer):
        if line.startswith("FIRST_FRAME "):
            if first is not None:
                raise ValueError("multiple first frames in one session")
            first = line.split()[1]
        if first and line.startswith("DIAG "):
            data = json.loads(line[5:], object_pairs_hook=unique)
            path.add((data["decoder_codec"], data["decoder_backend"], data["renderer"]))
    if len(path) != 1:
        raise ValueError("missing or changing Viewer diagnostics")
    codec, backend, renderer = path.pop()
    if codec != "H264" or backend != "D3D11" or not renderer:
        raise ValueError("unexpected Viewer decoder or renderer")
    return (
        windows[0][:2],
        first,
        dict(foreground=True, decoder_codec=codec, decoder_backend=backend, renderer=renderer),
    )


def read(directory, bounds):
    def rows(name):
        return [
            json.loads(line, object_pairs_hook=unique)
            for line in (directory / (name + ".jsonl")).read_text().splitlines()
        ]

    trial = json.loads((directory / "trial.json").read_text(), object_pairs_hook=unique)
    hashes = trial["binaries"]
    if (
        not isinstance(hashes, list)
        or len(hashes) != 2
        or len(set(hashes)) != 2
        or not all(re.fullmatch("[0-9a-f]{64}", h) for h in hashes)
    ):
        raise ValueError("need distinct Host and Viewer SHA-256 digests")
    host, viewer = rows("host"), rows("viewer")
    ice = dict(host=route(events(host)), viewer=route(events(viewer)))
    window, first, path = viewer_path(viewer)
    stream = [(row[2] + "\n").encode() for row in host if row[0] == "event"]
    parsed = list(video.parse(stream))
    samples = [row[1] for row in host if row[0] == "event" and row[2].startswith("VIDEO_SAMPLE ")]
    if len(parsed) != len(samples) or len(samples) < 2:
        raise ValueError("incomplete Host trace")
    # VIDEO_SAMPLE is relative to its own epoch. Estimate it from every FIFO arrival.
    epochs = [stamp - row["elapsed_ms"] * 1000 for stamp, row in zip(samples, parsed)]
    origin = median_low(epochs)
    if max(abs(t - origin) for t in epochs) > bounds[0]:
        raise ValueError("unstable Host sample epoch")
    clock, relay = clocks(rows("clock"), origin)
    rates = [
        list(map(int, line.split(",")))
        for line in (directory / "limits.csv").read_text().splitlines()
    ]
    stamps = [t * 1000 for t, _ in rates]
    if not rates or any(a >= b for a, b in zip(stamps, stamps[1:])):
        raise ValueError("missing or unordered effective rate changes")
    mapped, relay_stats = relay_times(relay, [trial["begin"], *stamps, trial["end"]], bounds)
    begin, end = max(mapped[:2]), mapped[-1]
    limits = [[t, rate] for t, (_, rate) in zip(mapped[1:-1], rates, strict=True)]
    limits[0][0] = begin
    if any(t <= begin or t >= end for t, _ in limits[1:]):
        raise ValueError("effective rate change outside measurement")
    source = [(row[2], row[1] - origin) for row in host if row[0] == "source"]
    ticks = [(row[2], row[1]) for row in viewer if row[0] == "tick"]
    aligned, stats = audit.calibrate(clock, ticks, begin, end, *bounds)
    ages = audit.frame_age(source, aligned, begin, end)
    generated = dict(source)
    if any(y[0] != x[0] + 1 for x, y in zip(source, source[1:])) or any(
        generated[f] > t - stats["error_us"] for f, t in aligned if begin <= t < end
    ):
        raise ValueError("missing source frame or ambiguous ordering")
    trace = b"".join((json.dumps(dict(row, schema=1)) + "\n").encode() for row in parsed)
    timeline = dict(
        binaries=trial["binaries"],
        samples_sha256=hashlib.sha256(trace).hexdigest(),
        source=source,
        viewer=ticks,
        clock=clock,
        limits=limits,
        end_us=end,
        **path,
    )
    summary = dict(
        window=window,
        first_frame=first,
        mode=trial["mode"],
        ice=ice,
        fallback=any("_FALLBACK" in s for s in events(host) + events(viewer)),
        **path,
        clock=stats,
        relay_clock=relay_stats,
        host_epoch_spread_us=max(epochs) - min(epochs),
        limits=limits,
        host_samples=len(parsed),
        source_frames=len(source),
        viewer_ticks=len(ticks),
        distinct_frames=len({f for f, t in aligned if begin <= t < end}),
        encoder_paths=sorted(
            {(r["encoder_codec"], r["encoder_backend"], r["encoder_path"]) for r in parsed}
        ),
        encodings=sorted(
            set((s["width"], s["height"], s["limit_bps"], s["sender_limit_bps"]) for s in parsed)
        ),
        **ages,
    )
    return parsed, trace, timeline, summary


def require_4k(samples, summary):
    """Reject a resized or otherwise ineligible tool check before export."""
    if (
        not samples
        or summary["window"] != [3840, 2160]
        or summary["first_frame"] != "3840x2160"
        or summary["fallback"]
        or summary["mode"] not in audit.CONTROLS
        or any(
            (r["width"], r["height"]) != (3840, 2160)
            or r["encoder_backend"] != "hardware"
            or r["encoder_path"] not in ("vea", "native")
            or r["encoder_codec"] != "H264"
            for r in samples
        )
    ):
        raise ValueError("not a 4K hardware trial")
    fixed = samples[:1] if summary["mode"] == "on" else samples
    for row in fixed:
        video.validate_limit(row, audit.FIXED)


def main():
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument("directory", type=Path)
    arg.add_argument("--max-error-us", type=int, required=True)
    arg.add_argument("--max-drift-ppm", type=int, required=True)
    arg.add_argument("--write-trace", type=Path, help="new .jsonl path for a 4K trial")
    args = arg.parse_args()
    try:
        samples, trace, timeline, summary = read(
            args.directory, (args.max_error_us, args.max_drift_ppm)
        )
        print(json.dumps(summary, indent=2))
        dest = args.write_trace
        if dest:
            require_4k(samples, summary)
            extra = dest.with_suffix(".timeline.json")
            if dest.suffix != ".jsonl" or extra.exists():
                raise ValueError("need unused trace and timeline paths")
            with dest.open("xb") as f:
                f.write(trace)
            with extra.open("x") as f:
                json.dump(timeline, f)
    except (ValueError, KeyError, IndexError, TypeError, OSError) as e:
        print(str(e), file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
