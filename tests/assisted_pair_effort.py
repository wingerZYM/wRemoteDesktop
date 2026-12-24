"""Offline review of one Windows pair preparation, including cancelled or failed runs."""
import argparse
import json
from pathlib import Path
import re

from assisted import Refused, require
from assisted_pair import HEX, Plan
from field_results import read_json, records
from verify_assisted_pair import verify


START = ("start", "offline_ok")
CLEANUP = ("cleanup", "cleaned")
NOTES = {"extra_prompts", "reopens", "manual_folds", "review_ms", "observation_ms"}


def review_attempt(marks, *, plan=None, host=None, viewer=None, notes=None):
    """The host owns one clock. Never add overlapping guest or observation times."""
    times = {}
    previous = 0
    for row in marks:
        key, tick = row["event"], row["tick_ms"]
        pinned = key in ("ready", "vm_roles", "auto_transfer", "vm_request")
        require(row.keys() == ({"event", "tick_ms", "plan"} if pinned else
                               {"event", "tick_ms"}) and key not in times and
                type(tick) is int and previous <= tick, "invalid-mark")
        if pinned:
            require(re.fullmatch(HEX, row["plan"]) and plan and row["plan"] == plan.sha256,
                    "wrong-attempt")
        times[key] = previous = tick
    order = tuple(times)
    require(order and order[0] == "start" and order[-1] in ("finished", "aborted"), "incomplete")
    success = order[-1] == "finished"
    automatic = "auto_transfer" in times
    vm = "vm_roles" in times
    reused = "session_reused" in times
    launch = "session_reused" if reused else "elevated"
    stages = START + ((launch,) if reused else ("uac_request", launch)) + ("ready",)
    if vm or reused:
        # Only the private VM driver can reuse the host process. It must
        # acknowledge the matching Viewer request before the test can pass.
        stages += ("vm_roles", "both_bound", "auto_transfer", "vm_request")
        target = 0 if reused else 1
    else:
        stages += ("both_bound", "auto_transfer") if automatic else ("both_bound",)
        target = 4 if automatic else 5
    if success:
        require(order[:-1] == stages + CLEANUP and plan and host and viewer, "incomplete-run")
    else:
        prefix = order[1:-1]
        count = next((i for i, key in enumerate(prefix) if key in CLEANUP), len(prefix))
        tail = prefix[count:]
        require(prefix[:count] == stages[1:1 + count] and tail == CLEANUP[:len(tail)]
                and (not tail or launch in times), "invalid-abort")
        require(host is None and viewer is None and notes is None, "aborted-attempt")

    def span(first, last):
        if first in times and last in times:
            return times[last] - times[first]
        return None

    total = span("start", order[-1])
    result = dict(outcome=order[-1], elapsed_ms=total,
                  offline_ms=span("start", "offline_ok"),
                  uac_requested="uac_request" in times, elevated="elevated" in times,
                  session_reused=reused,
                  uac_wait_ms=span("uac_request", "elevated" if "elevated" in times else "aborted"),
                  preparation_ms=span(launch, "ready"),
                  local_confirmation_ms=None if vm else span("ready", "both_bound"),
                  vm_binding_ms=span("vm_roles", "both_bound"),
                  vm_request_ms=span("auto_transfer", "vm_request"),
                  automatic_transfer_ms=span("both_bound", "auto_transfer"),
                  cleanup_ms=span("cleanup", "cleaned"), cleaned="cleaned" in times,
                  previous_actions=8, target_actions=target, observed_actions=None,
                  target_met=None, savings_ms=None)
    if not success:
        result["last_stage"] = next(k for k in reversed(stages) if k in times)
        result["failure_handling_ms"] = span("cleanup", "aborted")
        return result

    pair = verify(plan, host, viewer)
    require(max(pair["host_ms"], pair["viewer_ms"]) <= span(launch, "cleanup") + 1,
            "impossible-timing")
    del pair["batch"]
    result["pair"] = pair
    result["recorded_actions"] = {
        "uac": int("elevated" in times),
        "local_choices": 0 if vm else sum(r["event"] == "bound" for r in host + viewer),
        "transfer": 0 if automatic else sum(r["event"] == "code_entered" for r in viewer),
        "host_consent": 0 if vm else sum(r["event"] == "consent_accepted" for r in viewer),
    }
    if vm:
        result["automated_actions"] = dict(local_choices=2, transfer=1, host_consent=1)
    # Only a human can account for extra prompts, window management and observation.
    if notes is not None:
        # An operator can confirm the action counts without having timed every
        # glance. Keep unmeasured durations null instead of imputing zero.
        require(notes.keys() == NOTES | {"plan"} and notes["plan"] == plan.sha256 and
                all((k.endswith("_ms") and notes[k] is None) or
                    (type(notes[k]) is int and 0 <= notes[k] <= (total if k.endswith("_ms") else 99))
                    for k in NOTES), "invalid-observation")
        result["observations"] = {k: notes[k] for k in sorted(NOTES)}
        extra = sum(notes[k] for k in NOTES if not k.endswith("_ms"))
        result["observed_actions"] = sum(result["recorded_actions"].values()) + extra
        result["target_met"] = result["observed_actions"] == result["target_actions"]
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--marks", type=Path, required=True)
    parser.add_argument("--plan-sha256")
    for name in ("plan", "host", "viewer", "notes"):
        parser.add_argument("--" + name, type=Path)
    args = parser.parse_args()
    try:
        require(bool(args.plan) == bool(args.plan_sha256), "missing-plan-or-digest")
        result = review_attempt(list(records(args.marks)),
                                plan=Plan.load(args.plan, args.plan_sha256) if args.plan else None,
                                host=list(records(args.host)) if args.host else None,
                                viewer=list(records(args.viewer)) if args.viewer else None,
                                notes=read_json(args.notes) if args.notes else None)
    except (OSError, Refused, ValueError, KeyError, TypeError, AttributeError, OverflowError) as exc:
        parser.error(str(exc) if isinstance(exc, Refused) else "invalid attempt")
    print(json.dumps(result, indent=2))
    return 0 if result["outcome"] == "finished" else 1


if __name__ == "__main__":
    raise SystemExit(main())
