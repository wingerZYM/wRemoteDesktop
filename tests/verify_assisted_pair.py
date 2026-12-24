"""Read two A3 reports without opening a desktop, a network or the field ledger."""
import argparse
import json
from pathlib import Path
import re

from assisted import Refused, require
from assisted_pair import Plan, ROLES, STOP_AFTER, timestamp
from field_results import records


STEPS = {
    "host": ("code_shown", "prompt", "connected", "sharing", "stop_requested", "revoked",
             "old_code_invalid", "reaped"),
    "viewer": ("code_entered", "waiting_for_consent", "consent_accepted", "connected",
               "first_frame", "painted", "disconnected", "reaped"),
}
COMMON = {"source", "task", "event", "step", "elapsed_ms"}
EXTRA = {
    "prepared": {"programs", "prepared_at", "expires_at"},
    "bound": {"plan", "batch", "role"},
    "first_frame": {"size"},
    "sharing": {"transport"},
    "painted": {"transport", "draws"},
    "complete": {"cleaned"},
}


def review(plan, role, rows):
    events = ("prepared", "bound", *STEPS[role], "complete")
    require(tuple(r["event"] for r in rows) == events, "incomplete-or-unordered")
    first, bound = rows[:2]
    require(first["programs"] == {"client": plan.data["client"]}
            and first["step"] == "authorization"
            and bound["step"] == "local-check" and bound["role"] == role
            and bound["plan"] == plan.sha256 and bound["batch"] == plan.data["batch"],
            "wrong-authorization")
    begin = timestamp(first["prepared_at"])
    end = timestamp(first["expires_at"])
    require(plan.window[0] <= begin < end == plan.window[1], "wrong-window")
    times = {}
    previous = 0
    for row in rows:
        event, elapsed = row["event"], row["elapsed_ms"]
        require(row.keys() == COMMON | EXTRA.get(event, set())
                and row["source"] == "assisted" and row["task"] == "windows-" + role
                and type(elapsed) is int and previous <= elapsed <= 300000,
                "mixed-or-invalid-record")
        if event in STEPS[role]:
            require(row["step"] == event, "wrong-step")
        previous = elapsed
        times[event] = round(begin * 1000) + elapsed - first["elapsed_ms"]
    require(times["complete"] <= round(end * 1000) + 1
            and rows[-1]["cleaned"] is True and rows[-1]["step"] == "reaped", "not-cleaned-in-time")
    evidence = {r["event"]: r for r in rows}
    if role == "host":
        require(times["stop_requested"] - times["sharing"] >= STOP_AFTER * 1000 - 1,
                "stopped-too-soon")
        transport = evidence["sharing"]["transport"]
    else:
        require(re.fullmatch("[1-9][0-9]{0,4}x[1-9][0-9]{0,4}", evidence["first_frame"]["size"]),
                "missing-size")
        draws = evidence["painted"]["draws"]
        require(isinstance(draws, list) and len(draws) == 2 and all(
            type(count) is int and count > 0 for count in draws), "missing-draws")
        transport = evidence["painted"]["transport"]
    require(transport in ("udp", "tcp"), "unexpected-route")
    return times, transport


def verify(plan, host, viewer):
    h, protocol = review(plan, "host", host)
    v, other = review(plan, "viewer", viewer)
    require(protocol == other, "route-mismatch")
    # Both clocks must be set before the private network is isolated. Allow
    # 2 s for clock skew and polling. Never infer ordering within this margin.
    require(h["code_shown"] <= v["code_entered"] + 2000
            and v["code_entered"] <= h["prompt"] + 2000
            and h["prompt"] <= v["consent_accepted"] + 2000
            and v["consent_accepted"] <= h["connected"] + 2000
            and v["painted"] <= h["stop_requested"] + 2000
            and h["stop_requested"] <= v["disconnected"] + 2000,
            "incompatible-timelines")
    return dict(source="assisted", batch=plan.data["batch"], transport=protocol,
                host_ms=h["complete"] - h["prepared"],
                viewer_ms=v["complete"] - v["prepared"],
                host_confirm_ms=h["bound"] - h["prepared"],
                viewer_confirm_ms=v["bound"] - v["prepared"],
                entry_wait_ms=v["code_entered"] - v["bound"],
                consent_wait_ms=v["consent_accepted"] - v["waiting_for_consent"],
                first_frame_ms=v["first_frame"] - v["connected"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--plan", type=Path, required=True)
    parser.add_argument("--plan-sha256", required=True)
    for role in ROLES:
        parser.add_argument("--" + role, type=Path, required=True)
    args = parser.parse_args()
    try:
        plan = Plan.load(args.plan, args.plan_sha256)
        print(json.dumps(verify(plan, list(records(args.host)), list(records(args.viewer)))))
    except (Refused, OSError, ValueError, KeyError, TypeError, AttributeError, OverflowError) as exc:
        parser.error(str(exc) if isinstance(exc, Refused) else "invalid report")
