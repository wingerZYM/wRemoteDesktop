"""Recheck isolated assistance reports offline. Never writes to the field ledger."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re

from assisted import LINUX_TASKS, UPLOAD_TASKS, WINDOWS_TASKS, Refused, require
from assisted_upload import SAMPLE, SAMPLE_SHA256
from field_results import records
from session_report import summary


RENEW_HOLD = 1875
LIMITS = WINDOWS_TASKS | LINUX_TASKS | UPLOAD_TASKS


def review_overlap(task, rows):
    expire = task == "expire"
    count = 0 if expire else 2
    start = dict(event="start", rounds=1, directions=1, messages=count, motion=0,
                 prompt_seconds=1800, entry="direct", hold=0 if expire else RENEW_HOLD,
                 scenario="expire" if expire else "hold", renewals=0 if expire else 1,
                 file_overlap="expire" if expire else "continue-first")
    passed = dict(event="passed", round=1, host_index=0, messages=count)
    result = summary([start, *rows, passed, dict(event="complete")])
    require(result["complete"], "invalid-timeline")
    return dict(scenario=result["scenario"], samples=result["samples"],
                renewals=result["continued"], expiries=result["expired"], overlaps=result["overlaps"])


def verify(rows):
    require(len(rows) >= 3 and rows[0]["event"] == "authorized" and rows[-1]["event"] == "complete"
            and rows[-1].get("cleaned") is True, "incomplete")
    first = rows[0]
    task = first["task"]
    require(task in LIMITS and first.get("manual_steps") == 1, "invalid-authorization")
    previous = 0
    for row in rows:
        require(row["source"] == "assisted" and row["task"] == task
                and type(row["elapsed_ms"]) is int and row["elapsed_ms"] >= previous,
                "mixed-or-unordered")
        previous = row["elapsed_ms"]
    begin = datetime.fromisoformat(first["authorized_at"])
    end = datetime.fromisoformat(first["expires_at"])
    require(begin.tzinfo and end.tzinfo and begin < end, "invalid-authorization")
    window_ms = (end - begin).total_seconds() * 1000
    require(previous <= LIMITS[task] * 1000 and window_ms <= LIMITS[task] * 1000
            and previous - first["elapsed_ms"] <= window_ms + 1, "outside-authorization")
    checks = rows[1:-1]
    events = [r["event"] for r in checks]
    result = dict(task=task, elapsed_ms=previous)
    if task == "windows-settings":
        roles = {"client", "fixture"}
        require(events == ["verified"] * 3 + ["reaped"]
                and [r["step"] for r in checks] == ["temporary-profile-save", "discard-and-reopen",
                                                     "diagnostics", "exit"], "missing-windows-step")
    elif task == "windows-guards":
        roles = {"client", "fixture"}
        require(events == ["refused"] * 3 and [r["reason"] for r in checks] ==
                ["wrong-process", "inactive-control", "process-changed"], "missing-refusal")
    elif task == "file-protocol":
        roles = {"sender", "receiver"}
        require(events == ["verified", "verified"] and checks[0]["saved"] is False
                and checks[1]["saved"] is True and [r["step"] for r in checks] == ["reject", "success"]
                and all(r["transport"] == r["decision"] == "fixture" for r in checks),
                "missing-protocol-step")
        saved = checks[1]
        require(saved["size"] == len(SAMPLE) and saved["sha256"] == SAMPLE_SHA256,
                "sample-mismatch")
        result["sha256"] = saved["sha256"]
    elif task == "files":
        roles = {"host", "viewer", "server"}
        require(events == ["first_frame", "connected", "input_received", "input_paused",
                           "local_decision_required", "input_received", "withdrawn", "receipt",
                           "receipt", "disconnect_requested", "reaped", "verified", "session_closed"]
                and checks[6]["saved"] is False and [r["sequence"] for r in checks[7:9]] == [1, 2]
                and checks[-2]["withdrawals"] == 1 and checks[-2]["receipts"] == 2,
                "invalid-file-session")
    elif task in ("renew", "expire"):
        roles = {"host", "viewer", "server"}
        require(events[-2:] == ["verified", "session_closed"] and events.count("button_ready") == 1
                and "prompt" in events and events.index("button_ready") == events.index("prompt") + 1,
                "missing-reminder")
        button = checks[events.index("button_ready")]
        delay = button["after_prompt_ms"]
        require(type(delay) is int and 0 <= delay <= 8000 and
                abs(button["elapsed_ms"] - checks[events.index("prompt")]["elapsed_ms"] - delay) <= 100,
                "invalid-button-timing")
        timeline = [r for r in checks[:-2] if r["event"] != "button_ready"]
        # Session time starts at the first frame, after authorization. Allow
        # for seconds rounded to two decimals and milliseconds to integers.
        require(all(0 <= r["seconds"] * 1000 <= r["elapsed_ms"] + 6 for r in timeline),
                "invalid-session-clock")
        details = review_overlap(task, timeline)
        require(all(checks[-2][key] == value for key, value in details.items()), "wrong-summary")
        result.update(details, button_ms=delay)
    else:
        raise Refused("unknown-task")
    require(first["programs"].keys() == roles
            and all(re.fullmatch("[0-9a-f]{64}", value) for value in first["programs"].values()),
            "missing-program")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", type=Path, nargs="+")
    args = parser.parse_args()
    for path in args.reports:
        try:
            print(json.dumps(verify(list(records(path)))))
        except (Refused, OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
            parser.error(str(exc) if isinstance(exc, Refused) else "invalid report")
