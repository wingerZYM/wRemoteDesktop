"""Measure one controlled rate drop and restoration on the Host sample clock."""
import argparse
import json
from pathlib import Path
import subprocess
import zipfile

from replay_video import check_decision, decisions, records, replay


def window(rows, end, *, paint=False, earliest=0):
    """Rate over the last >=5 s of contiguous intervals, excluding pre-event data."""
    duration = total = 0
    seen = set()
    for row in reversed(rows[:end]):
        if row["elapsed_ms"] <= earliest or row["state"] == "baseline":
            break
        if paint:
            sequence = row.get("feedback_sequence")
            if not sequence or not row.get("visible") or "painted_frames" not in row:
                break
            if sequence in seen:
                continue
            if seen and sequence + 1 not in seen:
                break
            seen.add(sequence)
            interval = row.get("feedback_ms", 0)
            count = row["painted_frames"]
        else:
            interval = row["sample_ms"]
            count = row["primary_bytes"] * 8
        if not 0 < interval <= 3000 or row["elapsed_ms"] - interval < earliest:
            break
        duration += interval
        total += count
        if duration >= 5000:
            return round(total * 1000 / duration, 2)
    return None


def cap_recovery(low, after, restore, target, before_bps, *, simulated=False):
    """Only the cap and decision reason can be varied in an open-loop replay."""
    cap, reason = (("replay_bps", "replay_reason") if simulated else
                   ("applied_bps", "adapt_reason"))
    floor = min(r[cap] for r in low)
    result = dict(target_bps=target, before_bps=before_bps, low_bps=floor, status="no_drop",
                  after_low_bps=min(r[cap] for r in after), first_cut_after_restore_ms=None,
                  first_raise_ms=None, target_ms=None)
    previous = low[-1][cap]
    dropped = floor < target
    for row in after:
        elapsed = row["elapsed_ms"] - restore
        # A queued loss burst can reach the controller after the shaper
        # has lifted its limit. Never count that case as an uneventful run.
        if (result["first_cut_after_restore_ms"] is None and row[cap] < previous
                and row.get(reason) in ("congested", "severe")):
            result["first_cut_after_restore_ms"] = elapsed
        if (dropped and result["first_raise_ms"] is None and row[cap] > previous
                and row.get(reason) == "raise"):
            result["first_raise_ms"] = elapsed
        if row[cap] < target:
            dropped = True
            result["target_ms"] = None
        elif dropped and result["target_ms"] is None:
            result["target_ms"] = elapsed
        previous = row[cap]
    if dropped:
        result["status"] = "not_recovered" if result["target_ms"] is None else "recovered"
    elif min(floor, result["after_low_bps"]) < before_bps:
        result["status"] = "stayed_at_or_above_target"
    return result


def compare_capture(rows, drop, restore, target, controller):
    # Old logs with only a combined motion bit cannot isolate this input.
    if any(r.get("encoder_moving") not in (0, 1) or r.get("capture_moving") not in (0, 1)
           or r["streams"] != 1 for r in rows):
        raise ValueError("need separate motion signals from a single stream")
    # Replay from the start, including the initial window and all cooldowns.
    for row in decisions(rows, controller, 12000000):
        check_decision(row)
    masked = [dict(r, capture_moving=0) for r in rows]
    simulated = list(decisions(masked, controller, 12000000))
    low = [r for r in simulated if drop <= r["elapsed_ms"] < restore]
    after = [r for r in simulated if r["elapsed_ms"] >= restore]
    before_bps = next(r["replay_bps"] for r in reversed(simulated) if r["elapsed_ms"] < drop)
    return dict(capture_samples=sum(r["capture_moving"] for r in rows),
                changed_before_restore=any(r["replay_bps"] != r["applied_bps"]
                                           for r in simulated if r["elapsed_ms"] < restore),
                **cap_recovery(low, after, restore, target, before_bps, simulated=True))


def motion_run(after, restore, signal):
    """Measure observed motion, independently of throughput or eligibility to raise."""
    known = moving = duration = longest = 0
    for row in after:
        ms = row.get("sample_ms", 0)
        if (row["state"] == "baseline" or not 500 <= ms <= 2000
                or row.get(signal) not in (0, 1)):
            duration = 0
            continue
        known += 1
        if row[signal]:
            moving += 1
            duration += min(ms, row["elapsed_ms"] - restore)
            longest = max(longest, duration)
        else:
            duration = 0
    return dict(known=known, moving=moving if known else None,
                longest_ms=longest if known else None)


def encoder_activity(rows):
    """Count complete single-stream intervals. Never credit repeats as new inputs."""
    keys = ("encoder_inputs", "encoder_changes", "extrapolated_frames")
    totals = dict.fromkeys(keys, 0)
    intervals = 0
    for prev, row in zip(rows, rows[1:]):
        if (row["state"] == "baseline" or row["streams"] != 1
                or any(k not in prev or k not in row or row[k] < prev[k] for k in keys)):
            continue
        intervals += 1
        for key in keys:
            totals[key] += row[key] - prev[key]
    return dict(intervals=intervals, **totals) if intervals else None


def analyze(rows, drop, restore, controller=None):
    before = [r for r in rows if r["elapsed_ms"] < drop]
    low = [r for r in rows if drop <= r["elapsed_ms"] < restore]
    after = [r for r in rows if r["elapsed_ms"] >= restore]
    if not before or not low or not after or not 0 < drop < restore:
        raise ValueError("need samples before, during and after the drop")
    active = before[-1:] + low + after
    if len({(r["route_epoch"], r.get("adaptive_epoch")) for r in active}) != 1:
        raise ValueError("route changed during measurement")
    if any(not r.get("applied_bps") or not r.get("hard_bps") or r.get("applied_ok") != 1
           or r.get("adaptive_mode", "on") != "on"
           or r.get("adaptive_write") != 1 or r["applied_bps"] > r["hard_bps"] for r in active):
        raise ValueError("requires successful dynamic limit samples")
    if any(b["elapsed_ms"] - a["elapsed_ms"] > 3000 for a, b in zip(active, active[1:])):
        raise ValueError("gap in rate measurements")
    # A temporary low-resolution ceiling may still be active at restoration.
    # Never treat that ceiling as a permanent reduction of the recovery goal.
    target = min(before[-1]["applied_bps"], 5500000)
    if after[-1].get("device_reason") != "low-rate":
        target = min(target, after[-1]["hard_bps"])
    primary = window(before, len(before))
    paint = window(before, len(before), paint=True)
    if not primary:
        raise ValueError("no active five-second baseline")
    result = dict(drop_ms=drop, restore_ms=restore,
                  before_primary_bps=primary, before_paint_fps=paint,
                  bandwidth_ms=None, primary_85_ms=None, paint_85_ms=None,
                  post_target_primary_bps=None,
                  **cap_recovery(low, after, restore, target, before[-1]["applied_bps"]))
    result["post_restore_motion"] = dict(
        samples=len(after),
        idle=sum(r["adapt_reason"] == "idle" for r in after)
        if all("adapt_reason" in r for r in after) else None,
        encoder=motion_run(after, restore, "encoder_moving"),
        capture=motion_run(after, restore, "capture_moving"))
    result["post_restore_encoder"] = encoder_activity(after)
    # These are separate observations, not additive phases. Missing feedback
    # stays unknown. Rate recovery is inapplicable if the cap never fell.
    for i, row in enumerate(after):
        elapsed = row["elapsed_ms"] - restore
        # The first 85% crossing may precede the final cap recovery. Check
        # the first full window after that cap independently, without
        # searching for a later, better window if the data is incomplete.
        target_ms = result["target_ms"]
        if (target_ms is not None and elapsed >= target_ms + 5000
                and after[i - 1]["elapsed_ms"] < restore + target_ms + 5000):
            result["post_target_primary_bps"] = window(
                after, i + 1, earliest=restore + target_ms)
        if result["bandwidth_ms"] is None and row.get("available_bps", 0) >= target:
            result["bandwidth_ms"] = elapsed
        for key, reference, painting in (("primary_85_ms", primary, False), ("paint_85_ms", paint, True)):
            if reference and result[key] is None:
                value = window(after, i + 1, paint=painting, earliest=restore)
                if value is not None and value >= reference * .85:
                    result[key] = elapsed
    if controller is not None:
        result["open_loop_without_capture"] = compare_capture(
            rows, drop, restore, target, controller)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--drop-ms", type=int, required=True)
    parser.add_argument("--restore-ms", type=int, required=True)
    parser.add_argument("--end-ms", type=int, help="exclude the stop and subsequent samples")
    parser.add_argument("--compare-capture", type=Path, metavar="CONTROLLER",
                        help="verify original decisions, then replay without capture motion")
    args = parser.parse_args()
    try:
        rows = [r for r in replay(records(args.input))
                if args.end_ms is None or r["elapsed_ms"] < args.end_ms]
        print(json.dumps(analyze(rows, args.drop_ms, args.restore_ms,
                                 args.compare_capture and args.compare_capture.resolve())))
    except (OSError, ValueError, subprocess.SubprocessError, zipfile.BadZipFile) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
