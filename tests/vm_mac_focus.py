"""Read pinned assisted focus receipts without closing unrelated field checks."""
import hashlib
import json

from field_results import require, unique
from vm_mac_exchange import check_chat, check_disk, check_offer, expected_file
from vm_mac_regression import Incomplete, check_timing

SCOPE = {
    "focus": ("09", "关闭聊天及撤回后首键"),
    "renew-first": ("11", "先续期再撤回"),
    "withdraw-first": ("11", "先撤回再续期"),
}


def one(rows, name):
    found = [r for r in rows if r["event"] == name]
    require(len(found) == 1, f"missing or duplicate {name}")
    return found[0]


def ordered(rows, names):
    indices = [rows.index(one(rows, name)) for name in names]
    require(indices == sorted(indices), "unexpected event order")


def verify_keys(rows, mode):
    if mode == "focus":
        sequence = ["before", "close1", "close2", "close3", "close4", "pending", "withdrawn"]
        delivered = {0, 1, 2, 3, 4, 6}
    else:
        last = "renewed" if mode == "renew-first" else "withdrawn"
        sequence = ["initial", "before", "file", "both", last, "resumed", "stable"]
        delivered = {0, 1, 5, 6}
    keys = [r for r in rows if r["event"].startswith("key_")]
    require([r["event"][4:] for r in keys] == sequence, "missing key observations")
    count = 0
    for i, key in enumerate(keys):
        delta = int(i in delivered)
        require(key["active"] and key["closed"] and key["before"] == [count] * 2 + [0] * 5
                and key["delta"] == [delta] * 2 + [0] * 5, "focus or input leak")
        count += delta
        require(key["after"] == [count] * 2 + [0] * 5, "counter discontinuity")
    counts = {"TARGET_F8_DOWN": count, "TARGET_F8_UP": count}
    require(all(one(rows, k)["host"]["input"] == counts for k in ("after_input", "ended"))
            and not any(r["event"].startswith("canvas") for r in rows), "extra input")


def verify_attempt(rows, mode):
    prefix = ["BEGIN", "requested", "frame"]
    suffix = ["after_input", "ended", "final_disk_mac", "revoked", "reset", "PASS"]
    if mode == "focus":
        order = ["key_before", "chat_mac", "key_close1", "key_close4", "offer_mac",
                 "key_pending", "withdraw_mac", "key_withdrawn"]
        chat = one(rows, "chat_mac")
        check_chat(chat["sender"], chat["receiver"], chat["before"])
        typed = [r for r in rows if r["event"] == "chat_input"]
        require([r["iteration"] for r in typed] == [1, 2, 3, 4], "missing close cycle")
        for i, r in enumerate(typed, 1):
            close = rows.index(one(rows, f"key_close{i}"))
            require(r["localK"] and r["counters"] == [i] * 2 + [0] * 5 and rows.index(r) < close
                    and rows[close-1]["event"] == "do_mac_hide_mac", "chat focus")
    else:
        order = ["key_initial", "key_before", "offer_mac", "key_file", "pending",
                 "reminder", "button_enabled", "overlap", "key_both"]
        if mode == "renew-first":
            order += ["continued", "still_pending", "key_renewed", "withdraw_mac"]
        else:
            order += ["withdraw_mac", "key_withdrawn", "continued"]
        order += ["key_resumed", "key_stable"]
        check_timing("renew", one(rows, "reminder")["after"],
                     tuple(one(rows, "key_both")["delta"][:2]),
                     resumed=tuple(one(rows, "key_resumed")["delta"][:2]))
        require(0 <= one(rows, "button_enabled")["age"] <= one(rows, "continued")["age"] < 230,
                "button timing")
        require(one(rows, "overlap")["visible"], "no overlap")
    ordered(rows, prefix + order + suffix)
    verify_keys(rows, mode)
    offer, cancel = one(rows, "offer_mac"), one(rows, "withdraw_mac")
    tags = [r["event"][12:] for r in rows if r["event"].startswith("do_mac_init_")]
    require(len(tags) == 1, "file tag")
    one(rows, "do_win_init_" + tags[0])
    check_offer(offer["sender"], offer["receiver"])
    check_disk(expected_file("mac", tags[0]), offer["origin"])
    require(all(cancel[k]["canceled"] > offer[k]["canceled"] for k in ("sender", "receiver"))
            and not cancel["sender"]["withdraw"] and not cancel["receiver"]["accept"],
            "withdrawal incomplete")
    for row in rows:
        if row["event"] in ("offer_mac", "withdraw_mac", "final_disk_mac", "pending",
                            "overlap", "still_pending"):
            check_disk(None, row["disk"])
    frame, after = one(rows, "frame"), one(rows, "after_input")
    require(not one(rows, "requested")["viewer"]["frame"] and frame["viewer"]["frame"]
            and {"CONNECTED", "CONSENT_ACCEPTED"} <= set(frame["viewer"]["signals"])
            and frame["viewer"]["size"] == frame["host"]["size"]
            and after["viewer"]["positive"] >= 2, "consent or frames")
    require(all(after[k]["route"] == "direct" and after[k]["transport"] == "udp"
                and not one(rows, "ended")[k]["live"] for k in ("host", "viewer"))
            and one(rows, "revoked")["status"] == 404, "route or termination")


def pinned_reader(batch, pin):
    manifest = batch.parent / "EVIDENCE.sha256"
    require(not batch.is_symlink() and not manifest.is_symlink() and manifest.is_file(),
            "invalid evidence manifest")
    raw = manifest.read_bytes()
    require(hashlib.sha256(raw).hexdigest() == pin, "evidence manifest changed")
    entries = [line.split("  ", 1) for line in raw.decode().splitlines()]

    def checked(path, *, optional=False):
        name = path.relative_to(batch.parent).as_posix()
        matches = [row for row in entries if row[-1] == name]
        if optional and not matches and not path.exists() and not path.is_symlink():
            return None
        require(not path.is_symlink() and path.is_file(), "invalid receipt path")
        data = path.read_bytes()
        require(matches == [[hashlib.sha256(data).hexdigest(), name]], "receipt changed")
        return data.decode()

    return checked


def read_batch(batch, pin, packages):
    checked = pinned_reader(batch, pin)
    raw = checked(batch / "events.jsonl")
    admin = checked(batch / "admin.log").splitlines()
    clean = checked(batch.parent / "clean.log").splitlines()
    require(admin == ["VM_SCOPE_VERIFIED", "CONSOLE_VERIFIED", "DEFAULT_SWITCH_CONNECTED",
                      "VM_NAT_VERIFIED", "PRIVACY_BASELINE_OFF_VERIFIED", "READY",
                      "NAT_DETACHED", "PRIVACY_BASELINE_RESTORED", "TEMPORARY_STATE_REMOVED",
                      "ADMIN_END"] and clean == [
        f"{v} desktop=1 screen_recording=0 accessibility=0" for v in ("159", "138")] + [
            "probe disabled True", "no test processes or signaling file, app registrations removed",
            "temporary folder removed", "mac-stage-absent"], "cleanup incomplete")
    rows = [json.loads(line, object_pairs_hook=unique) for line in raw.splitlines()]
    require(all(r["source"] == "assisted" for r in rows), "wrong source")
    ordered(rows, ["PREPARED", "WAIT_UAC", "UAC_CONFIRMED", "GUEST_READY",
                   "OPERATOR_CONNECTED", "SUITE_END", "REAPED"])
    last = one(rows, "REAPED")
    require(rows[-1] == last and last["operator"] and last["guest"] and last["admin"] == 0,
            "incomplete teardown")
    artifacts = one(rows, "PREPARED")["artifacts"]
    index = {(p["baseline"], p["platform"]): p for p in packages}
    labels = [r["label"] for r in rows if r["event"] == "PASS"]
    modes = ["focus"] if len(labels) == 2 else ["renew-first", "withdraw-first"]
    require(labels == [v + "-win-" + m for v in ("159", "138") for m in modes]
            and len(labels) == one(rows, "SUITE_END")["planned"] == one(rows, "SUITE_END")["passed"],
            "wrong batch coverage")
    observations = []
    active = []
    for r in rows:
        if r["event"] == "BEGIN":
            require(not active and r["label"] in labels, "unexpected attempt")
            active.append(r)
        elif active:
            require(r.get("label") == active[0]["label"], "mixed sessions")
            active.append(r)
        elif r["event"] in ("PASS", "CASE_FAILED"):
            raise ValueError("result outside attempt")
        if r["event"] not in ("PASS", "CASE_FAILED"):
            continue
        attempt, active = active, []
        require(all(one(attempt, "reset")[k] for k in ("host", "viewer")), "missing reset")
        if r["event"] == "CASE_FAILED":
            continue
        v, _, mode = r["label"].split("-", 2)
        try:
            verify_attempt(attempt, mode)
        except Incomplete as exc:
            raise ValueError(str(exc)) from exc
        pair = {}
        for role, platform in (("host", "win-x64"), ("viewer", "mac-x64")):
            p = index[v, platform]
            require(artifacts[v][platform] == p["executable_sha256"], "wrong executable")
            pair[role] = {k: p[k] for k in ("archive", "archive_sha256", "executable_sha256")}
        case, description = SCOPE[mode]
        observations.append(dict(source="assisted", case=v + "-" + case, label=r["label"],
                                 description=description, evidence_sha256=pin, **pair))
    require(not active, "missing result")
    return observations
