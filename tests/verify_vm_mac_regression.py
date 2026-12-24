"""Replay the authorized VM/Mac driver's observations against the candidate manifest.

This checks completeness and timing. A reviewer still checks authorization,
the provenance of the log and the desktop/network cleanup independently.
"""
import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path
import re
import sys

from vm_mac_regression import Incomplete, check_timing, input_counts, plan, require


def manifest(root):
    expected = {}
    for version in ("159", "138"):
        entries = json.loads((root / (version + ".archives.json")).read_text())
        expected[version] = {}
        for platform in ("win-x64", "mac-x64"):
            pattern = f"-{version}-{platform}."
            entry, = [e for e in entries if pattern in e["name"]]
            name = entry["name"]
            require(Path(name).name == name and "\\" not in name, "invalid archive name")
            with (root / "candidate" / name).open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            require(digest == entry["sha256"], "archive digest")
            exe = entry["executable_sha256"]
            require(re.fullmatch("[a-f0-9]{64}", exe), "invalid executable digest")
            expected[version][platform] = exe
    return expected


def elapsed(start, end):
    return (datetime.fromisoformat(end["stamp"]) - datetime.fromisoformat(start["stamp"])).total_seconds()


def review_case(case, rows):
    """Review a single attempt, never combining observations from two invitations."""
    events = [r["event"] for r in rows]
    expected = ["requested"]
    if case.mode != "reject":
        expected += ["frame", "verified_input"]
    if case.mode in ("renew", "expire"):
        expected += ["pre_reminder", "reminder", "probe_while_paused"]
        expected += ["probe_after_renewal", "renewed"] if case.mode == "renew" else ["expired"]
    expected += ["ended", "revoked", "reset"]
    require([e for e in events if e in expected] == expected, "missing or unordered evidence")
    records = {r["event"]: r for r in rows}
    request, end, reset = (records[k] for k in ("requested", "ended", "reset"))
    initial = request["viewer"]
    require(request["host"]["live"] and request["host"]["card"] and initial["live"]
            and "CONSENT_REQUIRED" in initial["signals"] and not initial["frame"]
            and not {"CONNECTED", "CONSENT_ACCEPTED"}.intersection(initial["signals"]),
            "consent boundary")
    require(not end["host"]["live"] and not end["viewer"]["live"], "session still running")
    require(records["revoked"]["status"] == 404 and reset["host"] is True
            and reset["viewer"] is True, "revocation or cleanup")
    if case.mode == "reject":
        final = end["viewer"]
        require(not final["frame"] and "CONSENT_DECLINED" in final["signals"]
                and not {"CONNECTED", "CONSENT_ACCEPTED"}.intersection(final["signals"])
                and "frame" not in events, "rejection")
        return {}

    first, proof = records["frame"], records["verified_input"]
    viewer = proof["viewer"]
    require(first["viewer"]["frame"] and first["viewer"]["size"] == request["host"]["size"]
            and {"CONNECTED", "CONSENT_ACCEPTED"}.issubset(first["viewer"]["signals"]),
            "first frame")
    require(proof["host"]["live"] and proof["host"]["card"] and viewer["live"]
            and viewer["positive"] >= 3 and viewer["lastPaintMs"] in range(3500), "paint")
    before = input_counts(case.host, first["host"]["input"])
    after = input_counts(case.host, proof["host"]["input"])
    require(all(a > b for a, b in zip(after, before)), "input observations")
    if "remote_input_delta" in records:
        probe = records["remote_input_delta"]
        require(probe["stable"] is True and len(probe["counts"]) == len(after)
                and all(type(n) is int and n > 0 for n in probe["counts"]), "partial input probe")
    result = {"frame": viewer["size"], "viewerSamples": viewer["positive"]}
    if case.mode == "short":
        return result

    prompt = records["reminder"]
    require(prompt["host"]["reminder"] and prompt["host"]["live"] and prompt["viewer"]["live"]
            and records["pre_reminder"]["delivered"] == [1, 1], "reminder or prior input")
    paused = tuple(records["probe_while_paused"]["delivered"])
    renewed = case.mode == "renew"
    event = records["renewed" if renewed else "expired"]
    age = event["reminder"]
    check_timing(case.mode, age, paused, expiry=event.get("after"),
                 resumed=tuple(event["resumed"]) if renewed else None)
    require(paused == tuple(event["paused"]) and abs(elapsed(first, prompt) - age) <= 5
            and abs(prompt["seconds"] - first["seconds"] - age) <= 5, "inconsistent timer")
    if renewed:
        require(records["probe_after_renewal"]["delivered"] == [1, 1], "resumption")
    else:
        require(abs(elapsed(prompt, event) - event["after"]) <= 5, "inconsistent expiry")
    samples = [row for row in rows if row["event"] == "sample"]
    require(samples and all(s["host"]["live"] and s["host"]["card"] and s["viewer"]["live"]
                            for s in samples), "missing live observations")
    require(all(0 <= s["viewer"]["lastPaintMs"] < 3500 for s in samples)
            and samples[-1]["viewer"]["positive"] > viewer["positive"], "stalled viewer")
    times = [proof["seconds"], *(s["seconds"] for s in samples), end["seconds"]]
    require(all(0 <= b - a < 90 for a, b in zip(times, times[1:])), "sampling gap")
    result.update(reminder=age, after=event.get("after"), samples=len(samples))
    return result


def review(events, expected):
    require(events and all(r.get("source") == "assisted" for r in events), "wrong source")
    require(events[0]["event"] == "PREPARED" and events[0]["artifacts"] == expected,
            "package binding")
    require(events[-1]["event"] == "REAPED" and events[-1]["guest"] is True
            and events[-1]["operator"] is True and events[-1]["admin"] == 0, "cleanup")
    cases = {"-".join((c.version, c.host, c.mode)): c for c in plan()}
    active, passed = {}, {}
    for row in events:
        action, name = row["event"], row.get("label")
        require(action not in ("ERROR", "NEEDS_CLEANUP"), "interrupted batch")
        if name is None:
            continue
        require(name in cases, "unknown case")
        case = cases[name]
        if action == "requested":
            require(name not in active and name not in passed, "overlapping attempt")
            prerequisite = {"short": "reject", "renew": "short", "expire": "short"}.get(case.mode)
            if prerequisite:
                require(f"{case.version}-{case.host}-{prerequisite}" in passed, "missing prerequisite")
            active[name] = []
        if name in active:
            active[name].append(row)
        if action == "reset":
            require(row["viewer"] is True and row["host"] is True, "failed reset")
            rows = active.pop(name, [])
            if any(r["event"] == "revoked" for r in rows):
                passed[name] = review_case(case, rows)
    # The scheduler may keep supplemental sessions outside its main counter.
    # Count a case only once and only from the observations above.
    require(not active and passed.keys() == cases.keys(), "incomplete matrix")
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inputs", required=True, type=Path)
    parser.add_argument("--events", required=True, type=Path)
    args = parser.parse_args()
    try:
        with args.events.open(encoding="utf-8") as stream:
            cases = review([json.loads(line) for line in stream], manifest(args.inputs))
    except (Incomplete, OSError, ValueError, KeyError, TypeError) as error:
        print(str(error) if isinstance(error, Incomplete) else "invalid evidence", file=sys.stderr)
        return 1
    print(json.dumps({"source": "assisted", "cases": cases}, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
