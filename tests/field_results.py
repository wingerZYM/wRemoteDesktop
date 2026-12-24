"""Check an append-only field log against a frozen checklist and package map."""
import argparse
from collections import Counter
import csv
from dataclasses import dataclass, field
from datetime import datetime
import hashlib
import json
from pathlib import Path
import re


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate JSON key")
    return obj


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique)


def records(path):
    with path.open(encoding="utf-8") as stream:
        for number, line in enumerate(stream, 1):
            try:
                row = json.loads(line, object_pairs_hook=unique)
                require(isinstance(row, dict), "expected object")
                yield row
            except ValueError:
                raise ValueError(f"invalid JSON record at line {number}") from None


def name(value):
    return isinstance(value, str) and re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,95}", value)


def nonempty(row, *keys):
    return all(isinstance(row.get(k), str) and row[k].strip() for k in keys)


def signaling_group(row):
    if "signaling_group" not in row:
        return None
    group = row["signaling_group"]
    require(isinstance(group, str) and re.fullmatch(r"env-[A-Za-z][A-Za-z0-9-]{0,23}", group)
            and not re.search(r"[0-9]{12}", group), "invalid anonymous signaling group")
    return group


def interop_proof(row):
    """Only explicit first-frame evidence can establish a connection."""
    if "interop" not in row:
        return None
    data = row["interop"]
    keys = ("host_executable_sha256", "viewer_executable_sha256")
    require(isinstance(data, dict) and data.keys() <= {*keys, "first_frame", "signaling_group"}
            and data.get("first_frame") is True
            and all(isinstance(data.get(k), str) and re.fullmatch("[0-9a-f]{64}", data[k])
                    for k in keys), "invalid interop evidence")
    signaling_group(data)
    return data


def proof(row, root):
    require(name(row.get("evidence")), "use a local evidence filename")
    path = root / row["evidence"]
    require(not path.is_symlink() and path.is_file() and path.stat().st_size
            and digest(path) == row.get("evidence_sha256"), "missing or mismatched evidence")
    require(nonempty(row, "time") and datetime.fromisoformat(row["time"]).tzinfo is not None,
            "use an ISO timestamp with timezone")
    return path


@dataclass
class Check:
    case: str
    slot: str
    host: str
    viewer: str | None
    targets: tuple
    attempts: list = field(default_factory=list)
    needs_reverse: bool = False

    @property
    def status(self):
        # Retests never erase a failure or authorize shipment.
        states = {r["result"] for r in self.attempts}
        for status in ("blocked", "failed"):
            if status in states:
                return status
        return "passed" if "passed" in states and not self.needs_reverse else "pending"


def case_status(checks):
    states = {check.status for check in checks}
    return next(s for s in ("blocked", "failed", "pending", "passed") if s in states)


@dataclass
class Catalog:
    packages: dict
    cases: dict
    checks: dict
    hashes: dict
    plan: dict
    plan_sha256: str
    executables: dict
    calls: list = field(default_factory=list)
    unverified: list = field(default_factory=list)
    assisted: dict = field(default_factory=dict)


def frozen_plan(ledger):
    """Use the separately retained batch manifest, never a pin from the ledger."""
    ledger = ledger.absolute()
    path = ledger / "plan.json"
    manifest = ledger.parent / "SHA256SUMS"
    require(not ledger.is_symlink() and not path.is_symlink() and path.is_file()
            and not manifest.is_symlink() and manifest.is_file(), "missing frozen plan or batch SHA256SUMS")
    pins = []
    for line in manifest.read_text(encoding="utf-8").splitlines():
        entry = re.fullmatch(r"([0-9a-f]{64}) [ *](.+)", line)
        require(entry, "invalid batch SHA256SUMS")
        if Path(entry[2]) == Path(ledger.name) / "plan.json":
            pins.append(entry[1])
    data = path.read_bytes()
    sha = hashlib.sha256(data).hexdigest()
    require(pins == [sha], "missing, duplicate or changed plan.json in batch SHA256SUMS")
    return json.loads(data, object_pairs_hook=unique), sha


def load(folder, ledger):
    plan, plan_sha256 = frozen_plan(ledger)
    for filename in ("R3.csv", "packages.csv"):
        require(digest(folder / filename) == plan["sha256"][filename],
                f"frozen input changed: {filename}")
    packages, hashes, platforms, executables = {}, {}, {}, {}
    with (folder / "packages.csv").open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            base, platform = row["baseline"], row["platform"]
            require((base, platform) not in platforms, "duplicate package")
            for key in ("archive", "rollback"):
                package, sha = row[key], row[key + "_sha256"]
                require(name(package) and package not in hashes and re.fullmatch("[0-9a-f]{64}", sha),
                        "invalid package name or digest")
                hashes[package] = sha
                exe = row["executable_sha256" if key == "archive" else "rollback_executable_sha256"]
                require(re.fullmatch("[0-9a-f]{64}", exe), "invalid executable digest")
                executables[package] = exe
            packages[row["archive"]] = row
            platforms[base, platform] = row
    require(set(platforms) == {(b, p) for b in plan["baselines"] for p in plan["platforms"]}
            and packages, "incomplete package matrix")

    cases, checks, counts = {}, {}, Counter()
    with (folder / "R3.csv").open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            base = row["基线"]
            counts[base] += 1
            case = f"{base}-{counts[base]:02}"
            require(row["状态"] == "待协测" and nonempty(row, "平台或功能", "设备和条件", "角色方向", "预期结果"),
                    "invalid checklist template")
            cases[case] = row
            checks[case] = []
            for slot, pair in plan["cases"][case].items():
                require(name(slot) and isinstance(pair, list) and len(pair) == 2,
                        "invalid coverage slot")
                resolved = []
                for spec in pair:
                    if spec in (None, "*", "@"):
                        resolved.append(spec)
                    else:
                        old = spec.startswith("old:")
                        item = platforms[base, spec.removeprefix("old:")]
                        resolved.append(item["rollback" if old else "archive"])
                host, viewer = resolved
                require(host and (viewer is not None or row["角色方向"] == "Host"),
                        "missing required endpoint")
                targets = tuple(p for p in packages if p in resolved or
                                ("@" in resolved and packages[p]["baseline"] == base))
                require(targets, "slot covers no candidate")
                checks[case].append(Check(case, slot, host, viewer, targets))
            require(checks[case], "empty coverage")
    require(counts == plan["baselines"] and cases.keys() == plan["cases"].keys()
            and set(plan.get("switch_cases", [])) <= cases.keys(),
            "incomplete checklist mapping")
    require(set(packages) == {p for group in checks.values() for c in group for p in c.targets},
            "unreviewed package")
    return Catalog(packages, cases, checks, hashes, plan, plan_sha256, executables)


def endpoint(info, catalog):
    require(isinstance(info, dict) and name(info.get("device")) and nonempty(info, "system")
            and info.get("package") in catalog.hashes
            and info.get("sha256") == catalog.hashes[info["package"]], "invalid endpoint or package")
    return info["package"], info["device"]


def matches(catalog, base, spec, actual):
    if spec in ("*", "@"):
        return actual in catalog.packages and (
            spec == "*" or catalog.packages[actual]["baseline"] == base)
    return spec == actual


def read_attempts(catalog, ledger):
    seen, evidence = set(), set()
    groups = {}
    for n, row in enumerate(records(ledger / "runs.jsonl"), 1):
        case = row.get("case")
        require(case in catalog.cases and name(row.get("id")) and row["id"] not in seen,
                f"unknown case or duplicate attempt at line {n}")
        seen.add(row["id"])
        require(row.get("source") == "field" and row.get("result") in ("passed", "failed", "blocked")
                and nonempty(row, "configuration", "cleanup"), f"invalid field record at line {n}")
        if row["result"] != "passed":
            require(nonempty(row, "first_failure", "next"), "missing failure or retest details")
        path = proof(row, ledger / "evidence")
        host = endpoint(row.get("host"), catalog)
        viewer = endpoint(row["viewer"], catalog) if row.get("viewer") is not None else (None, None)
        require(host[1] != viewer[1], "same device at both endpoints")
        key = case, row["evidence_sha256"]
        require(key not in evidence, "duplicate evidence for the same case")
        evidence.add(key)
        base = catalog.cases[case]["基线"]
        covered = [c for c in catalog.checks[case] if matches(catalog, base, c.host, host[0])
                   and matches(catalog, base, c.viewer, viewer[0])]
        require(covered, f"wrong platform, version or role at line {n}")
        if row["result"] == "passed" and case in catalog.plan.get("switch_cases", []):
            from verify_route_switch import verify
            events = list(records(path))
            require(all(e.get("source") == "field" and e.get("run") == row["id"]
                        and "error_ms" in e for e in events),
                    "switch evidence must be from this field run")
            verify(events, row.get("limit_kbps", 12000), row.get("receive_mbps"))
            connection = interop_proof(events[0])
            require(all(interop_proof(e) == connection for e in events),
                    "inconsistent switch interop evidence")
        else:
            report = read_json(path)
            require(report.get("source") == "field" and report.get("run") == row["id"]
                    and report.get("case") == case and report.get("result") == row["result"]
                    and nonempty(report, "observation"), "missing or unrelated field observation")
            connection = interop_proof(report)
        # A single run may cover several checklist slots. Count it only once.
        if connection:
            require(viewer[0] and all(connection[role + "_executable_sha256"]
                                      == catalog.executables[row[role]["package"]]
                                      for role in ("host", "viewer")), "interop executable mismatch")
            groups[row["id"]] = connection.get("signaling_group")
            if row["result"] == "passed":
                catalog.calls.append(dict(id=row["id"], host=host[0], viewer=viewer[0],
                                          signaling_group=groups[row["id"]]))
        elif viewer[0] and row["result"] == "passed":
            catalog.unverified.append(row["id"])
        for check in covered:
            check.attempts.append(row)

    for case, group in catalog.checks.items():
        if catalog.cases[case]["角色方向"] != "双向":
            continue
        # A second call with the same roles is not the reverse call.
        calls = {r["id"]: (endpoint(r["host"], catalog), groups.get(r["id"]),
                           endpoint(r["viewer"], catalog))
                 for check in group for r in check.attempts if r["result"] == "passed"}
        directions = set(calls.values())
        for check in group:
            check.needs_reverse = not any(calls[r["id"]][::-1] in directions
                                          for r in check.attempts if r["id"] in calls)


def check_fields(folder, ledger, *, closeout=None):
    catalog = load(folder, ledger)
    read_attempts(catalog, ledger)
    # Keep the original field ledger strict. Authorized VM evidence has its own
    # frozen digest, paired reports, and a much narrower set of eligible slots.
    assisted = ledger / "assisted.json"
    if "assisted" in catalog.plan["sha256"] or assisted.exists() or assisted.is_symlink():
        from windows_vm_acceptance import accept
        require(not assisted.is_symlink() and assisted.is_file()
                and digest(assisted) == catalog.plan["sha256"].get("assisted"),
                "missing or changed authorized VM evidence")
        catalog.assisted = accept(catalog, read_json(assisted))
    if closeout:
        from verify_vm_mac_closeout import accept_closeout
        batch, pin = closeout
        catalog.assisted["closeout"] = accept_closeout(catalog, Path(batch), pin)
    return catalog


def write_results(catalog, output):
    with output.open("x", encoding="utf-8-sig", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["编号", "用例状态", "分项", "平台或功能", "设备和条件", "角色方向", "预期结果",
                         "Host 包", "Viewer 包", "分项状态", "验收记录数", "记录编号", "证据来源"])
        for case, group in catalog.checks.items():
            row = catalog.cases[case]
            for c in group:
                writer.writerow([case, case_status(group), c.slot, row["平台或功能"], row["设备和条件"], row["角色方向"],
                                 row["预期结果"], c.host, c.viewer, c.status, len(c.attempts),
                                 " ".join(r["id"] for r in c.attempts),
                                 " ".join(r["source"] for r in c.attempts)])


def arguments(parser):
    parser.add_argument("--inputs", type=Path, required=True, help="Frozen checklist and package CSVs")
    parser.add_argument("--ledger", type=Path, required=True, help="Plan, runs.jsonl and evidence/")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--closeout", nargs=2, metavar=("BATCH", "SHA256"),
                        help="Reviewed VM / Intel Mac closeout and pinned evidence manifest digest")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    arguments(parser)
    args = parser.parse_args()
    try:
        catalog = check_fields(args.inputs, args.ledger, closeout=args.closeout)
        write_results(catalog, args.output)
        by_base = {base: Counter(case_status(group) for case, group in catalog.checks.items()
                                 if catalog.cases[case]["基线"] == base)
                   for base in catalog.plan["baselines"]}
        print(json.dumps(dict(cases=len(catalog.cases), by_baseline=by_base, checks=Counter(
            c.status for group in catalog.checks.values() for c in group))))
    except (OSError, ValueError, KeyError, TypeError, AttributeError, csv.Error) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
