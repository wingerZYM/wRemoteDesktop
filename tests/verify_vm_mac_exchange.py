"""Check a lab exchange log against the Windows and Mac candidate archives."""
import argparse
import json
from pathlib import Path
import re
import sys

from verify_vm_mac_regression import elapsed, manifest
from vm_mac_exchange import check_chat, check_disk, check_offer, check_overlap, expected_file, plan
from vm_mac_regression import Incomplete, input_counts, require


def review_case(case, rows):
    records = {}
    for i, row in enumerate(rows):
        event = row["event"]
        if event == "sample" or event.startswith("do_"):
            continue
        require(event not in records, "duplicate observation")
        records[event] = (i, row)

    def one(name):
        require(name in records, "missing " + name)
        return records[name][1]

    def ordered(*steps):
        for a, b in zip(steps, steps[1:]):
            one(a)
            one(b)
            require(records[a][0] < records[b][0], "observation order")

    ordered("requested", "frame", "ended", "revoked", "reset")
    pending = one("requested")["viewer"]
    require("CONSENT_REQUIRED" in pending["signals"] and not pending["frame"]
            and not {"CONNECTED", "CONSENT_ACCEPTED"}.intersection(pending["signals"]),
            "premature connection")
    frame = one("frame")
    viewer = frame["viewer"]
    require(frame["host"]["card"] and viewer["frame"] and viewer["size"] == frame["host"]["size"]
            and {"CONNECTED", "CONSENT_ACCEPTED"}.issubset(viewer["signals"]), "frame")
    require(not one("ended")["host"]["live"] and not one("ended")["viewer"]["live"]
            and one("revoked")["status"] == 404, "disconnect")
    ids = [re.fullmatch(r"do_(mac|win)_init_([0-9a-f]{8})", r["event"]) for r in rows]
    tags = [(m[1], m[2]) for m in ids if m]
    require(len(tags) == 2 and tags[0] == (case.viewer, tags[1][1])
            and tags[1][0] == case.host, "test identity")
    result = {}
    if case.mode in ("deliver", "receive"):
        for side in ("mac", "win"):
            ordered("frame", "clip_probe_" + side, "clipboard_" + side, "ended")
            probe = one("clip_probe_" + side)
            require(probe["origin"] == probe["peer"] == {"ok": True, "safe": True}
                    and "missing_clipboard_" + side not in records, "clipboard transfer")
            if side == case.viewer or case.host == "win":
                chat = one("chat_" + side)
                check_chat(chat["sender"], chat["receiver"], chat["before"])
                ordered("clipboard_" + side, "chat_" + side, "offer_" + case.viewer)
    if case.mode in ("decline", "receive"):
        ordered("offer_" + case.viewer, "key_single", "pending_short", "ended")
        require(one("key_single")["counts"] == [0, 0], "input during file request")
        pending = one("pending_short")
        check_offer(pending["sender"], pending["receiver"])
        check_disk(None, pending["disk"])
    senders = (case.viewer, case.host) if case.mode in ("deliver", "decline") else (case.viewer,)
    for side in senders:
        begin = "offer_" + side
        last = "final_disk_" + side
        ordered("frame", begin, "ended", last, "revoked")
        offer = one(begin)
        check_offer(offer["sender"], offer["receiver"])
        check_disk(None, offer["disk"])
        source = expected_file(side, tags[0][1])
        check_disk(source, offer["origin"])
        saved = case.mode == "deliver"
        check_disk(source if saved else None, one(last)["disk"])
        if case.mode != "expire":
            action = {"deliver": "save", "decline": "reject"}.get(case.mode, "withdraw")
            name = action + "_" + side
            ordered(begin, name, "ended")
            finish = one(name)
            check_disk(source if saved else None, finish["disk"])
            for peer, receipt in (("sender", "peerSaved"), ("receiver", "saved")):
                field = receipt if saved else "canceled"
                require(finish[peer][field] > offer[peer][field], "missing file receipt")
            require(not finish["sender"]["withdraw"] and not finish["receiver"]["accept"],
                    "request still pending")
        if saved:
            result[side] = source["sha256"]
    if case.timer:
        finish = "expired" if case.mode == "expire" else "renewed"
        sequence = ["key_before", "offer_" + case.viewer, "key_file", "pending", "reminder",
                    "overlap", "key_both"]
        checks = ["pending", "overlap"]
        withdraw = "withdraw_" + case.viewer
        if case.mode == "expire":
            checks.append("still_pending")
            sequence += ["still_pending", "key_late"]
        elif case.version == "159":
            checks.append("still_pending")
            sequence += ["continued", "still_pending", "key_renewed", withdraw, "key_resumed"]
        else:
            sequence += [withdraw, "key_withdrawn", "continued", "key_resumed"]
        ordered(*sequence, finish, "ended")
        for name in checks:
            row = one(name)
            check_offer(row["sender"], row["receiver"])
            check_disk(None, row["disk"])
        last = one(finish)
        probes = {k.removeprefix("key_"): tuple(one(k)["counts"])
                  for k in sequence if k.startswith("key_")}
        require(probes == {k: tuple(v) for k, v in last["probes"].items()}, "probe summary")
        check_overlap(case, last["prompt"], probes, expiry=last.get("after"))
        # A closed chat can leave the Mac Viewer active without a focused video view.
        if case.viewer == "mac":
            for i, name in enumerate(sequence):
                if name.startswith("key_"):
                    focus = "canvas_" + name.removeprefix("key_")
                    ordered(sequence[i - 1] if i else "frame", focus, name)
        reminder = one("reminder")
        for event, expected in (("reminder", 1), ("ended", 2 if case.mode == "renew" else 1)):
            keys = input_counts(case.host, one(event)["host"]["input"])
            require(keys[:2] == (expected, expected), "test card input totals")
        require(reminder["host"]["reminder"] and reminder["host"]["live"] and reminder["viewer"]["live"]
                and abs(reminder["seconds"] - frame["seconds"] - last["prompt"]) <= 5
                and abs(elapsed(frame, reminder) - last["prompt"]) <= 5, "reminder clock")
        if case.mode == "expire":
            require(abs(elapsed(reminder, last) - last["after"]) <= 3
                    and elapsed(reminder, one("key_late")) >= 270, "expiry clock")
        samples = [r for r in rows if r["event"] == "sample"]
        require(samples and all(r["host"]["live"] and r["host"]["card"] and r["viewer"]["live"]
                                and 0 <= r["viewer"]["lastPaintMs"] < 3500 for r in samples)
                and samples[-1]["viewer"]["positive"] > viewer["positive"], "live samples")
        stamps = [frame["seconds"], *(r["seconds"] for r in samples), one("ended")["seconds"]]
        require(all(0 <= b - a < 115 for a, b in zip(stamps, stamps[1:])), "sampling gap")
        result.update(prompt=last["prompt"], expiry=last.get("after"))
    return result


def check_cleanup(marks):
    required = ("PRIVACY_BASELINE_OFF_VERIFIED", "GUEST_KEYBOARD_VERIFIED", "READY",
                "NAT_DETACHED", "PRIVACY_BASELINE_RESTORED", "TEMPORARY_STATE_REMOVED", "ADMIN_END")
    require(tuple(m for m in marks if m in required) == required
            and not any(m.startswith("Failure") for m in marks), "guest settings or network cleanup")


def review(events, expected):
    require(events and all(r["source"] == "assisted" for r in events), "source")
    require(events[0]["event"] == "PREPARED" and events[0]["artifacts"] == expected,
            "package binding")
    require(events[-1]["event"] == "REAPED" and events[-1]["guest"] is True
            and events[-1]["operator"] is True and events[-1]["admin"] == 0, "cleanup")
    cases = {c.label: c for c in plan()}
    active, rows, passed = None, [], {}
    for row in events:
        event, label = row["event"], row.get("label")
        require(event not in ("ERROR", "NEEDS_CLEANUP"), "interrupted")
        if event == "BEGIN":
            require(active is None and label in cases and label not in passed, "unexpected start")
            active, rows = label, []
        elif active is not None:
            require(label == active, "overlapping attempts")
            if event == "reset":
                require(row["viewer"] is True and row["host"] is True, "reset failed")
            if event in ("PASS", "CASE_FAILED"):
                require(rows and rows[-1]["event"] == "reset", "missing reset")
                if event == "PASS":
                    passed[label] = review_case(cases[label], rows)
                active = None
            else:
                rows.append(row)
        else:
            require(event not in ("PASS", "reset", "CASE_FAILED"), "missing start")
    require(active is None and cases.keys() == passed.keys(), "incomplete exchange matrix")
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inputs", required=True, type=Path)
    parser.add_argument("--events", required=True, type=Path)
    args = parser.parse_args()
    try:
        check_cleanup(args.events.with_name("admin.log").read_text(encoding="ascii").splitlines())
        with args.events.open(encoding="utf-8") as stream:
            result = review([json.loads(line) for line in stream], manifest(args.inputs))
    except (Incomplete, OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        print(str(error) if isinstance(error, Incomplete) else "invalid evidence", file=sys.stderr)
        return 1
    print(json.dumps({"source": "assisted", "cases": result}, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
