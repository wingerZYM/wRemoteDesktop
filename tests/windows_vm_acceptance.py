"""Import reviewed, authorized Windows guest runs and replay their evidence.

Run on the machine with access to the controller's records. Only the sanitized
pair of reports and fixed receipts enter assisted.json. A reviewer pins this
file in a NEW plan before the ordinary checklist and release checks use it.
Never accept a self-reported summary, run a lab script, or edit the field log.
"""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import sys

from field_results import digest, load, name, records, require, unique
from windows_vm_cases import TASKS, review_pair, valid_field


VERSIONS = ("159", "138")
ROLES = ("host", "viewer")
FILE_FLAGS = "rejected cancelled saved clean inputRecovered".split()
UPGRADE_FLAGS = "oldStarted settingSaved reopened rollback retained diagnosed licensed restored".split()
HEX = re.compile("[0-9a-f]{64}")
# The first four links exercise same-version and cross-baseline connections.
# The last four complete the opposite one-way mode of A through D.
MATRIX = [(a, b, "both") for a, b in (("n159", "n159"), ("n138", "n138"),
                                        ("n159", "n138"), ("n138", "n159"))]
for base, mode in (("159", "send"), ("138", "receive")):
    MATRIX += [("n" + base, "o" + base, mode), ("o" + base, "n" + base, mode)]


def cases(task):
    """Return the exact expected roles and ordered actions, independent of the driver."""
    if task == "X":
        return MATRIX
    if task in ("A", "B", "C", "D"):
        return [(c.client("host"), c.client("viewer"), c.action) for c in TASKS[task]]
    require(task in ("F", "H", "S", "T"), "unexpected VM task")
    current = "n159" if task in ("F", "S") else "n138"
    actions = ("toHost", "toViewer") if task in ("F", "H") else ("upgrade",)
    return [(current, current, action) for action in actions]


def packages(catalog):
    result = {}
    for package, row in catalog.packages.items():
        if row["platform"] == "win-x64" and row["baseline"] in VERSIONS:
            result["n" + row["baseline"]] = package
            result["o" + row["baseline"]] = row["rollback"]
    require(len(set(catalog.executables[p] for p in result.values())) == 4,
            "missing or ambiguous Windows executables")
    return result


def collect(root, run, binaries):
    """Check the local controller's independent digests, role order and cleanup."""
    require(name(run), "invalid VM run name")
    path = root / (run + ".log")
    steps = root / (run + ".marks.jsonl")
    require(not path.is_symlink() and not steps.is_symlink(), "unexpected controller link")
    log = path.read_text(encoding="utf-8-sig").splitlines()
    require(len(log) > 2 and log[-1] == "Completed" and log[1].startswith("Request "),
            "incomplete VM run")
    task = log[1].removeprefix("Request ")
    expected = cases(task)
    count = len(expected)
    for base in VERSIONS:
        key = "n" + base
        require(log.count(f"Selected client {key} {binaries[key]}") == 1,
                "controller candidate selection mismatch")
    syncs = [f"Both completed sync{i}{j}" for i, (_, _, action) in enumerate(expected, 1)
             for j in range(1, 1 + (8 if task in ("F", "H") else
                                    7 if task in ("A", "B", "C", "D") and action == "both" else 4))]
    require([line for line in log if line.startswith("Both completed sync")] == syncs,
            "missing or out-of-order VM barriers")
    marks = list(records(steps))
    require([m["event"] for m in marks] == ["start", "offline_ok", "session_reused"] +
            ["auto_transfer"] * count + ["cleanup", "cleaned", "finished"],
            "missing transfer or cleanup receipts")
    ticks = [m["tick_ms"] for m in marks]
    require(all(type(n) is int and n >= 0 for n in ticks) and ticks == sorted(ticks),
            "invalid VM event order")
    bindings = [re.fullmatch(r"Host=(\S+) Viewer=(\S+)", line) for line in log]
    matches = [m.groups() for m in bindings if m]
    require(len(matches) == 1 and len(set(matches[0])) == 2, "missing distinct VM roles")
    job = dict(run=run, task=task, cleaned=True, controller_sha256=digest(path),
               marks_sha256=digest(steps), transfers=[m["plan"] for m in marks[3:-3]])
    for role, device in zip(ROLES, matches[0]):
        file = root / (run + "." + role + ".jsonl")
        require(not file.is_symlink() and file.stat().st_size <= 65536, "invalid VM report")
        raw = file.read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        for suffix in ("console=ready", "one-shot launcher removed",
                       "identity matched. Media, settings, unlocked console and .stop OK",
                       "report SHA256 " + sha + ", last event=complete, status=OK",
                       "helper and per-user test files removed; no client, server or listener",
                       "temporary firewall rules removed"):
            require(log.count(device + " " + suffix) == 1, "missing verified " + role + " receipt")
        for binary, expected in binaries.items():
            require(log.count(f"{device} verified {binary} client {expected}") == 1,
                    "missing verified Windows executable")
        job[role] = dict(sha256=sha, jsonl=raw.decode("utf-8"))
    return job


def valid_metric(key, value):
    if key in ("exe", "oldExe", "sha256"):
        return isinstance(value, str) and HEX.fullmatch(value)
    if key == "group":
        return isinstance(value, str) and re.fullmatch(r"env-[a-f]{16}", value)
    if key in FILE_FLAGS + UPGRADE_FLAGS:
        return type(value) is int and value in (0, 1)
    if key == "action" and value in ("toHost", "toViewer", "upgrade"):
        return True
    if key == "bytes":
        return type(value) is int and value == 512017
    return valid_field(key, value)


def endpoint(report, count):
    raw = report["jsonl"]
    require(isinstance(raw, str) and len(raw) <= 65536 and raw.endswith("\n") and
            hashlib.sha256(raw.encode("utf-8")).hexdigest() == report["sha256"],
            "changed VM report")
    rows = [json.loads(line, object_pairs_hook=unique) for line in raw.splitlines()]
    require(len(rows) == count + 1 and rows[-1] == {"restored": 1, "source": "assisted"},
            "missing VM settings restoration")
    for row in rows:
        require(isinstance(row, dict) and all(valid_metric(k, v) for k, v in row.items()),
                "unexpected VM metric")
    return rows


def check_case(task, pair, number, spec, exes):
    host, viewer, action = spec
    for idx, (row, binary) in enumerate(zip(pair, (host, viewer))):
        require(row["case"] == number and row["binary"] == binary and row["action"] == action
                and row["exe"] == exes[binary], "wrong VM direction, order, action or executable")
        flags = ["exit", "connected"] + (["accepted", "frame"] if idx else
                                         ["prompt", "revoked", "stop", "oldInvalid"])
        require(row["ice"] == "udp" and all(row.get(k) == 1 for k in flags), "missing VM link proof")
        if idx:
            require(len(row["draws"]) == 2 and min(row["draws"]) > 0, "missing fresh VM frames")
        if task in ("F", "H"):
            # The direction is in the payload. Echoing the previous direction is not a pass.
            data = hashlib.shake_256(f"wRD-2.3.9-{binary[1:]}-{action}".encode("ascii")).digest(512017)
            require(all(row.get(k) == 1 for k in FILE_FLAGS) and row["bytes"] == len(data)
                    and row["sha256"] == hashlib.sha256(data).hexdigest(), "file acceptance failed")
        elif task in ("X", "S", "T"):
            sending = action == "both" or action == ("send" if binary.startswith("n") else "receive")
            require(row["files"] == 0 and row["chat"] == row["copy"] == 1 and
                    pair[1 - idx]["clip"] == ("received" if sending else "unchanged"),
                    "VM permissions mismatch")
            if action == "upgrade":
                require(row["oldExe"] == exes["o" + binary[1:]]
                        and all(row.get(k) == 1 for k in UPGRADE_FLAGS), "incomplete upgrade proof")


def accept(catalog, data):
    """Recompute all credited checks, including role-specific legacy permissions."""
    names = packages(catalog)
    exes = {b: catalog.executables[p] for b, p in names.items()}
    require(data["source"] == "assisted" and data["packages_sha256"] == catalog.plan["sha256"]["packages.csv"]
            and data["executables"] == exes and data["jobs"], "wrong VM release scope")
    jobs, calls, modes = [], [], {}
    seen = {r["id"] for checks in catalog.checks.values() for c in checks for r in c.attempts}
    tasks, receipts = set(), set()
    for job in data["jobs"]:
        task, run = job["task"], job["run"]
        expected = cases(task)
        require(name(run) and run not in seen and task not in tasks and job["cleaned"] is True,
                "duplicate or unclean VM run")
        seen.add(run)
        tasks.add(task)
        require(isinstance(job["transfers"], list) and len(job["transfers"]) == len(expected),
                "unmatched VM transfers")
        for sha in [job["controller_sha256"], job["marks_sha256"], *job["transfers"],
                    job["host"]["sha256"], job["viewer"]["sha256"]]:
            require(isinstance(sha, str) and HEX.fullmatch(sha) and sha not in receipts,
                    "invalid or reused VM receipt")
            receipts.add(sha)
        reports = [endpoint(job[role], len(expected)) for role in ROLES]
        groups = {row["group"] for rows in reports for row in rows[:-1]}
        require(len(groups) == 1, "inconsistent VM signaling group")
        group, = groups
        if task in ("A", "B", "C", "D"):
            require(not any(review_pair(task, *reports)), "legacy permission check failed")
        for i, spec in enumerate(expected, 1):
            check_case(task, [rows[i-1] for rows in reports], i, spec, exes)
            h, v, action = spec
            ref = f"{run}-{i}"
            require(ref not in seen, "duplicate VM case")
            seen.add(ref)
            if task == "X":
                # All eight links must come from the same controller job. Never
                # combine a reused alias with a different run or field source.
                calls.append(dict(id=ref, host=names[h], viewer=names[v], signaling_group=group))
            if h.startswith("o") or v.startswith("o"):
                modes.setdefault((h, v), {})[action] = ref
        description = ("跨基线及上版同组互通" if task == "X" else
                       "双向文件确认与哈希" if task in ("F", "H") else
                       "升级、回退与设置" if task in ("S", "T") else "上版权限交集")
        jobs.append(dict(run=run, task=task, description=description, count=len(expected),
                         source="assisted", result="passed",
                         pairs=[[names[h], names[v]] for h, v, _ in expected]))
    for (h, v), proofs in modes.items():
        if set(proofs) != {"off", "both", "send", "receive"}:
            continue
        role = "host" if h.startswith("n") else "viewer"
        case = h[1:] + ("-15" if role == "host" else "-16")
        targets = catalog.checks.get(case, [])
        require(len(targets) == 1 and targets[0].slot == "win-x64-" + role
                and (targets[0].host, targets[0].viewer) == (names[h], names[v])
                and case not in catalog.plan.get("switch_cases", []),
                "wrong VM checklist scope")
        for ref in proofs.values():
            targets[0].attempts.append(dict(id=ref, source="assisted", result="passed"))
    return dict(jobs=jobs, calls=calls)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inputs", type=Path, required=True)
    parser.add_argument("--ledger", type=Path, required=True)
    parser.add_argument("--reports", type=Path, required=True, help="Reviewed VM controller output")
    parser.add_argument("--runs", nargs="+", required=True, help="Approved completed run identifiers")
    args = parser.parse_args()
    try:
        catalog = load(args.inputs, args.ledger)
        exes = {b: catalog.executables[p] for b, p in packages(catalog).items()}
        data = dict(source="assisted", packages_sha256=catalog.plan["sha256"]["packages.csv"],
                    executables=exes, jobs=[collect(args.reports, r, exes) for r in args.runs])
        accept(catalog, data)
        output = args.ledger / "assisted.json"
        with output.open("x", encoding="utf-8") as f:
            json.dump(data, f, sort_keys=True, indent=2)
            f.write("\n")
        print("Pin sha256.assisted in the new plan and refresh its external digest:", digest(output))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, csv.Error) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
