"""Replay an assisted closeout batch. Do not promote scoped results to complete field slots."""
import argparse
import json
from pathlib import Path
import re

from verify_vm_mac_exchange import check_cleanup, review_case as review_exchange
from verify_vm_mac_regression import elapsed, manifest, review_case as review_call
from vm_mac_closeout import plan, resource_summary
from vm_mac_regression import Case, Incomplete, require


def review_home(rows):
    result = {}
    names = [r["event"] for r in rows]
    require(names[0] == "launchers" and names[-2:] == ["reconnected", "reset"], "launcher scope")
    host_home = rows[0]["host_home"]
    require(type(host_home) is bool, "unknown launcher")
    previews = [r for r in rows if r["event"] in ("preview", "preview_incomplete")]
    roles = ["viewer", "host"] if host_home else ["viewer"]
    require([r["role"] for r in previews] == roles, "preview coverage")
    expected = ["launchers"]
    for turn, outcome in enumerate(("declined", "first_frame", "first_frame")):
        expected.extend(["waiting", outcome, "idle"])
        group = rows[len(expected)-3:len(expected)]
        require(all(r["turn"] == turn for r in group) and group[-1]["status"] == 404,
                "wrong turn or invitation not revoked")
        if turn == 1:
            expected.extend(r["event"] for r in previews)
    require(names == expected + ["reconnected", "reset"], "launcher order")
    require(rows[-2]["same_viewer"] is True and rows[-2]["same_host"] is host_home
            and rows[-2]["distinct_codes"] == 3, "reconnect scope")
    result["sameViewer"] = True
    result["sameHost"] = host_home
    result["preview"] = {r["role"]: r["event"] == "preview" for r in previews}
    result["previewDirect"] = {r["role"]: r["direct_udp"] for r in previews
                               if r["event"] == "preview"}
    return result


def review_one(case, rows):
    require(rows and rows[-1]["event"] == "reset" and rows[-1]["host"] is True
            and rows[-1]["viewer"] is True, "reset incomplete")
    if case.mode == "home":
        return review_home(rows)
    if case.mode == "short":
        result = review_call(Case(case.version, case.host, case.mode), rows)
    else:
        result = review_exchange(case, rows)
    if case.timer:
        buttons = [r for r in rows if r["event"] == "button_enabled"]
        require(len(buttons) == 1 and 0 <= buttons[0]["age"] < 20, "button missing")
        names = [r["event"] for r in rows]
        require(names.index("reminder") < names.index("button_enabled") < names.index("key_both")
                and abs(elapsed(rows[names.index("reminder")], buttons[0]) - buttons[0]["age"]) <= 2,
                "button order")
        result.update(enabledAfter=buttons[0]["age"], resources=resource_summary(rows))
    states = [r for r in rows if r["event"] in ("frame", "verified_input", "sample", "ended")]
    routes = {}
    for role in ("host", "viewer"):
        observed = {(s[role]["route"], s[role]["transport"]) for s in states if s[role]["route"]}
        routes[role] = sorted("/".join(p) for p in observed)
    result.update(routes=routes, directBoth=all(r == ["direct/udp"] for r in routes.values()),
                  positive=max(s["viewer"]["positive"] for s in states))
    return result


def check_batch(events):
    """Bind the attempts to the authorized run and to the active Mac package."""
    order = ["PREPARED", "WAIT_UAC", "UAC_CONFIRMED", "GUEST_READY",
             "OPERATOR_CONNECTED", "PREFLIGHT", "MAC_READY", "BASELINE_DONE",
             "MAC_READY", "BASELINE_DONE", "SUITE_END", "REAPED"]
    markers = [r for r in events if r["event"] in order]
    require([r["event"] for r in markers] == order, "missing or duplicate batch marker")
    preflight = markers[5]
    require(preflight["windows"]["desktop"] is True and preflight["mac"]["desktop"] is True,
            "desktop unavailable")
    for v, start, end in (("159", markers[6], markers[7]), ("138", markers[8], markers[9])):
        require(start["label"] == end["label"] == v, "wrong Mac baseline")
        attempts = [r["label"] for r in events[events.index(start):events.index(end)]
                    if r["event"] == "PASS"]
        require(sorted(attempts) == sorted(c.label for c in plan(v)), "wrong batch coverage")
    return {k: preflight["windows"][k] for k in ("outputs", "inputs")}


def replay(events, expected, *, complete=True):
    require(events and all(r["source"] == "assisted" for r in events), "source")
    require(events[0]["event"] == "PREPARED" and events[0]["artifacts"] == expected, "packages")
    cases = {c.label: c for v in ("159", "138") for c in plan(v)}
    passed, aborted = {}, {}
    active = None
    rows = []
    for r in events:
        name, label = r["event"], r.get("label")
        require(name not in ("ERROR", "NEEDS_CLEANUP"), "batch interrupted")
        if name == "BEGIN":
            require(active is None and label in cases and label not in passed, "unexpected case")
            active, rows = label, []
        elif name in ("PASS", "CASE_FAILED"):
            require(active is not None and active == label and rows
                    and sum(row["event"] == "reset" for row in rows) == 1
                    and rows[-1]["event"] == "reset" and rows[-1]["host"] is True
                    and rows[-1]["viewer"] is True, "incomplete attempt")
            if name == "PASS":
                passed[label] = review_one(cases[label], rows)
            else:
                aborted[label] = aborted.get(label, 0) + 1
            active = None
        elif active:
            require(label == active, "mixed attempts")
            rows.append(r)
        else:
            require(name in ("PREPARED", "ADMIN", "WAIT_UAC", "UAC_CONFIRMED", "GUEST_READY",
                             "OPERATOR_CONNECTED", "PREFLIGHT", "WAIT_MAC_PERMISSIONS", "MAC_READY",
                             "CHECKPOINT", "DECISION", "BASELINE_DONE", "SUITE_END", "REAPED"),
                    "observation outside attempt")
    result = dict(source="assisted", cases=passed, aborted=aborted)
    if complete:
        require(not active and passed.keys() == cases.keys(), "incomplete matrix")
        result["windowsAudio"] = check_batch(events)
        require(events[-2]["event"] == "SUITE_END" and events[-2]["passed"]
                == events[-2]["planned"] == len(cases), "missing suite end")
        last = events[-1]
        require(last["event"] == "REAPED" and last["guest"] is True and last["operator"] is True
                and last["admin"] == 0, "incomplete cleanup")
    return result


def review_menu(rows, version, role, pair):
    """Allow the diagnostic action to succeed while recording a missing menu title."""
    require(all(r["source"] == "assisted" and r["baseline"] == version for r in rows)
            and rows[0]["artifacts"] == pair, "wrong menu evidence")
    order = [r["event"] for r in rows]
    if order[1:2] == ["wait_menu"]:
        order.pop(1)
    if role == "host":
        require(order == ["start", "requested", "progress", "progress", "progress",
                          "menu", "revoked", "reset"], "Mac Host diagnostics sequence")
        initial = next(r["viewer"] for r in rows if r["event"] == "requested")
        require(not initial["frame"] and "CONSENT_REQUIRED" in initial["signals"], "consent")
        progress = [r for r in rows if r["event"] == "progress"]
        require(all(r["host"]["live"] and r["viewer"]["live"] and r["viewer"]["frame"]
                    and r["host"]["size"] == r["viewer"]["size"]
                    and {"CONNECTED", "CONSENT_ACCEPTED"} <= set(r["viewer"]["signals"])
                    for r in progress), "missing frames")
        peers = [r["viewer"] for r in progress]
        require(0 < peers[0]["positive"] < peers[-1]["positive"], "no ongoing paint")
    else:
        require(role == "viewer" and order == ["start", "waiting", "frame", "revoked", "menu",
                                              "reset"], "Mac Viewer diagnostics sequence")
        peers = [r["host"] for r in rows if r["event"] == "frame"]
        require(peers[0]["live"] and "CONNECTED" in peers[0]["signals"], "not connected")
    require(next(r["status"] for r in rows if r["event"] == "revoked") == 404
            and rows[-1]["host"] is True and rows[-1]["viewer"] is True, "menu cleanup")
    obs = next(r["observation"] for r in rows if r["event"] == "menu")
    require(all(obs[k] in (True, 1) for k in ("entry", "trusted", "opened", "previewButton",
                                            "session", "clean", "rawLogsOff", "dismissed")),
            "missing or unsafe diagnostic preview")
    direct = all((p["route"], p["transport"]) == ("direct", "udp") for p in peers + [obs])
    require(obs["limit_ok"] == "1" and 0 < int(obs["limit_bps"]) <= 100000000, "limit")
    if role == "host":
        require(obs["sender_ok"] == "1" and obs["sender_limit_bps"] == obs["limit_bps"],
                "sender limit")
    return dict(directBoth=direct, limitBps=int(obs["limit_bps"]), preview=True,
                helpTitle=bool(obs["helpTitle"] and not obs["titleEmpty"]),
                sessionTitle=bool(obs["sessionTitle"]))


def attach_expiry(catalog, result, pin):
    """Map only 12 / 14 and only the exact Intel pair. Never touch other scopes."""
    updates = []
    for v in ("159", "138"):
        by_platform = {r["platform"]: name for name, r in catalog.packages.items()
                       if r["baseline"] == v}
        for host, viewer, suffix in (("win", "mac", "12"), ("mac", "win", "14")):
            case = v + "-" + suffix
            label = v + "-" + host + "-expire"
            require(label in result["cases"] and not result["aborted"].get(label),
                    "expiry attempt requires review")
            checks = [c for c in catalog.checks[case] if c.slot == "expire-mac-x64"]
            pair = (by_platform[host + "-x64"], by_platform[viewer + "-x64"])
            require(len(checks) == 1 and (checks[0].host, checks[0].viewer) == pair
                    and set(checks[0].targets) == set(pair) and not checks[0].needs_reverse
                    and case not in catalog.plan.get("switch_cases", []), "wrong expiry scope")
            updates.append((checks[0], label))
    for check, label in updates:
        check.attempts.append(dict(id=f"vm-{pin[:16]}-{label}", source="assisted", result="passed"))


def accept_closeout(catalog, batch, pin):
    from field_results import unique
    from vm_mac_focus import pinned_reader
    try:
        checked = pinned_reader(batch, pin)
        check_cleanup(checked(batch / "admin.log").splitlines())
        clean = checked(batch.parent / "clean.log").splitlines()
        require(clean == [f"{v} desktop=1 screen_recording=0 accessibility=0"
                          for v in ("159", "138")] + [
                              "probe disabled True", "menu probe disabled True",
                              "no test processes or signaling file, app registrations removed",
                              "temporary folder removed", "mac-stage-absent"]
                and checked(batch.parent / "final.locked").strip() == "locked", "Mac cleanup")
        expected = {v: {p["platform"]: p["executable_sha256"] for p in catalog.packages.values()
                        if p["baseline"] == v and p["platform"] in ("win-x64", "mac-x64")}
                    for v in ("159", "138")}
        raw = checked(batch / "events.jsonl")
        require(not re.search(r'\b[0-9]{12}\b|RDS1\||"invite"', raw), "unsafe log")
        rows = [json.loads(s, object_pairs_hook=unique) for s in raw.splitlines()]
        result = replay(rows, expected)
        menus = {}
        for v, pair in expected.items():
            for role, prefix in (("host", "menu"), ("viewer", "viewer")):
                path = batch / f"{prefix}-{v}.jsonl"
                receipt = checked(path, optional=True)
                if receipt is not None:
                    extra = [json.loads(line, object_pairs_hook=unique)
                             for line in receipt.splitlines()]
                    menus[v + "-" + role] = review_menu(extra, v, role, pair)
        result.update(evidence_sha256=pin, artifacts=expected, menus=menus)
        attach_expiry(catalog, result, pin)
        return result
    except (Incomplete, IndexError) as exc:
        raise ValueError(str(exc)) from exc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inputs", required=True, type=Path)
    parser.add_argument("--batch", required=True, type=Path)
    args = parser.parse_args()
    try:
        raw = (args.batch / "events.jsonl").read_text(encoding="utf-8")
        require(not re.search(r'\b[0-9]{12}\b|RDS1\||"invite"', raw), "unsafe log")
        check_cleanup((args.batch / "admin.log").read_text(encoding="utf-8").splitlines())
        result = replay([json.loads(s) for s in raw.splitlines()], manifest(args.inputs))
        print(json.dumps(result, indent=2))
    except (KeyError, TypeError, ValueError, IndexError, Incomplete, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
