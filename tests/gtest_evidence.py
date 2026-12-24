"""Read the existing immutable R3 inputs. Never write to the field ledger."""
from collections import Counter
import hashlib
import json
from pathlib import Path
import re

from field_results import check_fields, require, unique
from release_review import read_approvals, review, verify_archives


def supplemental_calls(catalog, args, approvals, new, old):
    # A frozen review can supply separately reviewed assisted directions.
    # Never import slot verdicts, approvals, unknown groups or R2 calls from it.
    require(args.closeout and not catalog.assisted.get("calls"),
            "supplement needs its original closeout and no competing assisted calls")
    path, pin = args.review
    raw = Path(path).read_bytes()
    require(hashlib.sha256(raw).hexdigest() == pin, "review digest mismatch")
    report = json.loads(raw, object_pairs_hook=unique)
    require(report["supplement"]["evidence_sha256"] == args.closeout[1] and
            report["closeout"] == catalog.assisted["closeout"], "different batch")
    calls = report["interop"]["assisted"]["calls"]
    require(len(calls) == len({c["id"] for c in calls}), "duplicate assisted call")
    catalog.assisted["calls"] = [{k: c[k] for k in
                                  ("id", "host", "viewer", "signaling_group", "scope")}
                                 for c in calls]
    expected = review(catalog, approvals, new, old)
    require(all(report[k] == value for k, value in expected.items()),
            "review is inconsistent with ledger or artifacts")


def serialize(catalog, approvals):
    bases = list(catalog.plan["baselines"])
    require(len(set(bases)) == len(bases) == 2, "expected two baselines")
    labels = {}
    for package, row in catalog.packages.items():
        label = "AB"[bases.index(row["baseline"])]
        labels[package] = label
        labels[row["rollback"]] = label.lower()
    rows, slots, calls = [], {}, []
    for case, checks in catalog.checks.items():
        require(checks, "empty case")
        for check in checks:
            name = re.sub("[^A-Za-z0-9_]", "_", f"Case_{case}_{check.slot}")
            require(name not in slots and check.targets, "duplicate or empty slot")
            states = Counter(a["result"] for a in check.attempts)
            require(set(states) <= {"passed", "failed", "blocked"}, "unknown result")
            approved = sum((case, check.slot, p) in approvals for p in check.targets)
            slots[name] = dict(case=case, slot=check.slot, targets=list(check.targets),
                               runs=[a["id"] for a in check.attempts])
            rows.append(f'{name} {states["passed"]} {states["failed"]} {states["blocked"]} '
                        f'{int(check.needs_reverse)} {len(check.targets)} {approved}')
    for source, observations in (("field", catalog.calls),
                                 ("assisted", catalog.assisted.get("calls", []))):
        groups = {}
        for call in observations:
            group = call["signaling_group"]
            group_id = groups.setdefault(group, len(groups) + 1) if group else 0
            pair = labels[call["host"]] + labels[call["viewer"]]
            # Old-to-old and mixed-old calls cannot satisfy any required direction.
            if pair in ("AA", "AB", "BA", "BB", "Aa", "aA", "Bb", "bB"):
                calls.append(f"{source} {group_id} {pair}")
    return [f"{len(rows)} {len(calls)}", *rows, *calls], slots


def network(args, catalog):
    """Read only the batch's pinned network report and matching Linux builds."""
    if not args.closeout:
        return {"Missing": {}}
    from verify_route_switch import verify
    from vm_mac_focus import pinned_reader
    batch, pin = args.closeout
    batch = Path(batch)
    read = pinned_reader(batch, pin)
    raw = read(batch.parent / "network.json", optional=True)
    if raw is None:
        return {"Missing": {}}
    observations = json.loads(raw, object_pairs_hook=unique)

    def records(key, suffix=".jsonl"):
        rows = [json.loads(line, object_pairs_hook=unique)
                for line in read(batch.parent / (key + suffix)).splitlines()]
        require(rows, f"empty receipt {key}")
        return rows

    cases = {}
    for base in catalog.plan["baselines"]:
        binary, = (p["executable_sha256"] for p in catalog.packages.values()
                   if p["baseline"] == base and p["platform"] == "linux-x64")
        for peer in catalog.plan["baselines"]:
            key = f"net-{base}-{peer}"
            rows = records(key)
            require(rows[0] == dict(event="launch", h=base, v=peer) and
                    all(sum(r["event"] == e for r in rows) == 1 for e in ("first", "stopped")),
                    f"incomplete direct call {key}")
            media, = (r for r in rows if r["event"] == "media")
            roles = ("host", "viewer")
            limits = [s for role in roles for s in media[role]["limits"]]
            require(all(media[role]["limits"] for role in roles) and
                    all("max=100000000" in s and ("ok=1" in s) != ("ok=0" in s) for s in limits),
                    f"missing or unexpected direct limit {key}")
            row = dict(positive=media["positive"], frames=media["frames"],
                       ice={role: media[role]["ice"] for role in roles},
                       sender_write_ok=all("ok=1" in s for s in limits))
            require(row == observations[key] and
                    (not row["sender_write_ok"] or rows[-1]["event"] == "reaped"),
                    f"direct call summary mismatch {key}")
            cases[key] = row
        for route in ("block", "open", "dual"):
            key = f"switch-{base}-{route}"
            rows = records(key)
            require(rows[-1]["event"] == "clean" and
                    rows[-1]["eligible"] is observations[key]["eligible"],
                    f"missing cleanup or changed switch status {key}")
            if rows[-1]["eligible"]:
                require(verify(records(key, ".timeline"), 3200) == observations[key]["verified"],
                        f"changed switch timeline {key}")
            else:
                incomplete, = (r for r in rows if r["event"] == "incomplete")
                require(incomplete["reason"] == observations[key]["reason"], "changed reason")
            cases[key] = observations[key]
        for variant in ("relay-udp", "relay-tls", "relay-tcp", "loss-tcp", "fresh-tcp"):
            event, proto = variant.split("-")
            key = f"{event}-{base}-{proto}"
            rows = records(key)
            require(rows[0]["binaries"] == [binary, binary] and
                    rows[0]["limit_kbps"] == 3200 and rows[0]["modes"] == ["default"] and
                    sum(r["event"] == "complete" for r in rows) == 1, "wrong network run")
            row, = (r for r in rows if r["event"] in ("passed", "disconnected"))
            require(row == observations[key], "changed network result")
            cases[key] = row
    return {k.replace("-", "_"): v for k, v in cases.items()}


def load(args):
    require(__debug__, "do not use optimized Python for release evidence")
    require(args.inputs and args.rollback, "release requires --inputs and --rollback")
    ledger = args.ledger or args.inputs / "field"
    catalog = check_fields(args.inputs, ledger, closeout=args.closeout)
    new, old = verify_archives(catalog, args.inputs, args.candidate or args.inputs / "candidate",
                               args.rollback)
    approvals = read_approvals(catalog, ledger, args.approvals)
    if args.review:
        supplemental_calls(catalog, args, approvals, new, old)
    lines, slots = serialize(catalog, approvals)
    observations = network(args, catalog)
    lines.append(str(len(observations)))
    lines.extend(f"{name} {json.dumps(row, allow_nan=False)}" for name, row in observations.items())
    return "\n".join(lines) + "\n", dict(plan_sha256=catalog.plan_sha256, slots=slots,
                                         network=list(observations))
