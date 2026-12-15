"""Summarize isolated wRD session JSONL, preserving incomplete or failed runs."""
import argparse
import json
from math import ceil
from pathlib import Path
from statistics import median


def distribution(values):
    values = sorted(values)
    result = dict(n=len(values), median=median(values), worst=max(values))
    if len(values) >= 20:
        result["p95"] = values[ceil(.95 * len(values)) - 1]
    return result


def summary(events):
    if not events or events[0]["event"] != "start":
        raise ValueError("missing start record")
    first = events[0]
    passed = [r for r in events if r["event"] in ("passed", "disconnected")]
    failures = sum(r["event"] == "failed" for r in events)
    modes = first.get("modes", [])
    count = first["rounds"] * (len(modes) or first.get("directions", 1))
    complete = (events[-1]["event"] == "complete" and not failures and len(passed) == count
                and count > 0 and sum(e["event"] == "start" for e in events) == 1
                and sum(e["event"] == "complete" for e in events) == 1)
    result = dict(complete=complete, passed=len(passed), expected=count, failures=failures)
    if modes:
        expected = [f"{n+1:03}-{i+1:02}-{mode}" for n in range(first["rounds"])
                    for i, mode in enumerate(modes)]
        result["complete"] &= [r["tag"] for r in passed] == expected
        if first["interrupt"]:
            result["complete"] &= all(r["event"] == "disconnected" for r in passed)
            if passed:
                result["disconnect_ms"] = distribution([r["elapsed_ms"] for r in passed])
        else:
            result["complete"] &= [r["mode"] for r in passed] == modes * first["rounds"]
            result["paint_fps"] = {}
            for mode in sorted(set(modes)):
                values = [r["median_motion_fps"] for r in passed if r["mode"] == mode]
                if values:
                    result["paint_fps"][mode] = dict(n=len(values), median=median(values),
                                                     worst=min(values))
    elif "messages" in first:
        expected = [(n+1, i) for n in range(first["rounds"]) for i in range(first["directions"])]
        result["complete"] &= [(r["round"], r["host_index"]) for r in passed] == expected
        result["receipts"] = sum(r["messages"] for r in passed)
        result["complete"] &= all(r["messages"] == first["messages"] for r in passed)
    else:
        result["complete"] &= all(r["round"] == n+1 and r["host_index"] == n % 2
                                  for n, r in enumerate(passed))
        if passed:
            result["connect_ms"] = distribution([r["connect_ms"] for r in passed])
            result["last_launchers"] = passed[-1]["launchers"]
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+")
    args = parser.parse_args()
    ok = True
    for index, path in enumerate(args.logs):
        try:
            with path.open() as stream:
                result = summary([json.loads(line) for line in stream])
        except (OSError, KeyError, ValueError, TypeError, AttributeError):
            result = dict(complete=False, invalid=True)
        print(json.dumps(dict(input=index, **result)))
        ok &= result["complete"]
    raise SystemExit(0 if ok else 1)


if __name__ == "__main__":
    main()
