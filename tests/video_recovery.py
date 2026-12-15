"""Measure one controlled rate drop and restoration on the Host sample clock."""
import argparse
import json
from pathlib import Path

from replay_video import records, replay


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


def analyze(rows, drop, restore):
    before = [r for r in rows if r["elapsed_ms"] < drop]
    low = [r for r in rows if drop <= r["elapsed_ms"] < restore]
    after = [r for r in rows if r["elapsed_ms"] >= restore]
    if not before or not low or not after or not 0 < drop < restore:
        raise ValueError("need samples before, during and after the drop")
    active = before[-1:] + low + after
    if len({(r["route_epoch"], r.get("adaptive_epoch")) for r in active}) != 1:
        raise ValueError("route changed during measurement")
    if any(not r.get("applied_bps") or not r.get("hard_bps") or r.get("applied_ok") != 1
           or r.get("adaptive_write") != 1 or r["applied_bps"] > r["hard_bps"] for r in active):
        raise ValueError("requires successful dynamic limit samples")
    if any(b["elapsed_ms"] - a["elapsed_ms"] > 3000 for a, b in zip(active, active[1:])):
        raise ValueError("gap in rate measurements")
    # A temporary low-resolution ceiling may still be active at restoration.
    # Never treat that ceiling as a permanent reduction of the recovery goal.
    target = min(before[-1]["applied_bps"], 5500000)
    if after[-1].get("device_reason") != "low-rate":
        target = min(target, after[-1]["hard_bps"])
    floor = min(r["applied_bps"] for r in low)
    primary = window(before, len(before))
    paint = window(before, len(before), paint=True)
    if not primary:
        raise ValueError("no active five-second baseline")
    result = dict(drop_ms=drop, restore_ms=restore, target_bps=target, low_bps=floor,
                  before_primary_bps=primary, before_paint_fps=paint,
                  status="no_drop" if floor >= target else "not_recovered",
                  bandwidth_ms=None, first_raise_ms=None, target_ms=None,
                  primary_85_ms=None, paint_85_ms=None)
    # These are separate observations, not additive phases. Missing feedback
    # stays unknown. Rate recovery is inapplicable if the cap never fell.
    previous = low[-1]["applied_bps"]
    for i, row in enumerate(after):
        elapsed = row["elapsed_ms"] - restore
        if result["bandwidth_ms"] is None and row.get("available_bps", 0) >= target:
            result["bandwidth_ms"] = elapsed
        for key, reference, painting in (("primary_85_ms", primary, False), ("paint_85_ms", paint, True)):
            if reference and result[key] is None:
                value = window(after, i + 1, paint=painting, earliest=restore)
                if value is not None and value >= reference * .85:
                    result[key] = elapsed
        if floor < target:
            if (result["first_raise_ms"] is None and row["applied_bps"] > previous
                    and row.get("adapt_reason") == "raise"):
                result["first_raise_ms"] = elapsed
            if row["applied_bps"] < target:
                result["target_ms"] = None
            elif result["target_ms"] is None:
                result["target_ms"] = elapsed
        previous = row["applied_bps"]
    if result["target_ms"] is not None:
        result["status"] = "recovered"
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--drop-ms", type=int, required=True)
    parser.add_argument("--restore-ms", type=int, required=True)
    args = parser.parse_args()
    try:
        print(json.dumps(analyze(list(replay(records(args.input))), args.drop_ms, args.restore_ms)))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
