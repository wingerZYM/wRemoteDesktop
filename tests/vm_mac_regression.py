"""Cross-platform QA plan. Desktop drivers run outside the distributed client.

The caller binds a verified, authorized guest and a foreground Mac to two
request/reply functions. Never write their raw traffic to an evidence file.
"""
from dataclasses import dataclass
import re
import time


@dataclass(frozen=True)
class Case:
    version: str
    host: str
    mode: str

    def __post_init__(self):
        if (self.version not in ("159", "138") or self.host not in ("win", "mac")
                or self.mode not in ("reject", "short", "renew", "expire")):
            raise ValueError("unexpected test case")


def plan():
    for version in ("159", "138"):
        for host in ("win", "mac"):
            for mode in ("reject", "short"):
                yield Case(version, host, mode)
        for mode in ("renew", "expire"):
            for host in ("win", "mac"):
                yield Case(version, host, mode)


class Incomplete(RuntimeError):
    """Missing observation. Only use fixed messages, never invitation data."""


def require(condition, reason):
    if not condition:
        raise Incomplete(reason)


def input_counts(host, evidence):
    names = (("TARGET_F8_DOWN", "TARGET_F8_UP", "TARGET_K_DOWN", "TARGET_K_UP",
              "TARGET_CLICK", "SCROLL_UP", "SCROLL_DOWN") if host == "win" else
             ("TEST_F8", "UP_F8", "TEST_K", "UP_K", "TARGET_CLICK",
              "WHEEL_POSITIVE", "WHEEL_NEGATIVE", "HORIZONTAL_POSITIVE", "HORIZONTAL_NEGATIVE"))
    return tuple(evidence.get(key, 0) for key in names)


def check_timing(mode, prompt_age, pause_keys, *, expiry=None, resumed=None):
    require(mode in ("renew", "expire"), "timer mode")
    require(1770 <= prompt_age <= 1830, "unexpected reminder time")
    require(pause_keys == (0, 0), "input delivered during reminder")
    if mode == "renew":
        require(resumed == (1, 1) and expiry is None, "input did not resume")
    else:
        require(resumed is None and expiry is not None and 293 <= expiry <= 310,
                "unexpected automatic end")


def run_case(case, peers, profile, invalid, emit, *, clock=time.monotonic, sleep=time.sleep):
    """Run one case, disposing both sessions even when one endpoint fails.

    The caller checks the package bindings and serializes access to each
    desktop. A successful return requires acknowledgement of both resets.
    """
    require(re.fullmatch(r"RDS1\|127\.0\.0\.1\|[0-9]{1,5}\|[A-Za-z0-9_-]{43}", profile)
            and 0 < int(profile.split("|")[2]) <= 65535, "expected loopback broker")
    host, viewer = (peers["win"], peers["mac"]) if case.host == "win" else (peers["mac"], peers["win"])
    mode = case.mode
    started = clock()

    def wait_for(read, seconds, reason, interval=.25):
        until = clock() + seconds
        while True:
            value = read()
            if value:
                return value
            require(clock() < until, reason)
            sleep(interval)

    def snapshot(h, v, label):
        keys = ("live", "elapsed", "frame", "size", "signals", "positive", "samples",
                "route", "codec", "transport", "gap", "lastPaintMs", "input", "reminder",
                "reminderAge", "card")
        emit(label, host={k: h[k] for k in keys if k in h},
             viewer={k: v[k] for k in keys if k in v}, seconds=round(clock() - started, 3))

    def live():
        h, v = host("status"), viewer("status")
        require(h["live"] and h["card"] and v["live"], "unexpected end")
        return h, v

    def delta(before, after):
        return tuple(y - x for x, y in zip(before, after))

    def focus_card():
        # Consent and reminder windows can still be relinquishing the foreground.
        wait_for(lambda: host("focus")["ok"], 10, "focus test card", .5)

    def counts():
        return input_counts(case.host, host("status")["input"])

    def key():
        before = counts()
        require(viewer("keys")["ok"], "send key")
        sleep(1.5)
        return delta(before, counts())[:2]

    def wait_until(target):
        while clock() < target:
            h, v = live()
            snapshot(h, v, "sample")
            sleep(min(30, max(0, target - clock())))

    try:
        for peer in (host, viewer):
            state = peer("ping")
            require(state["ready"] and not state["busy"], "desktop unavailable")
        viewer(f"begin {case.version} viewer {mode} {profile}")
        offer = host(f"begin {case.version} host {mode} {profile}")
        code = offer["invite"]
        require(isinstance(code, str) and re.fullmatch("[0-9]{12}", code), "bad invitation")
        require(viewer("enter " + code)["sent"], "invitation delivery")
        wait_for(lambda: "CONSENT_REQUIRED" in viewer("status")["signals"], 37, "no consent request")
        h, v = live()
        require(not v["frame"] and not {"CONNECTED", "CONSENT_ACCEPTED"}.intersection(v["signals"]),
                "early frame or consent")
        snapshot(h, v, "requested")
        require(host("grant")["ok"], "confirmation failed")
        if mode == "reject":
            wait_for(lambda: not viewer("status")["live"], 18, "waiting for rejection")
            v = viewer("status")
            require("CONSENT_DECLINED" in v["signals"] and not v["frame"]
                    and not {"CONNECTED", "CONSENT_ACCEPTED"}.intersection(v["signals"]),
                    "rejection not confirmed")
        else:
            wait_for(lambda: viewer("status")["frame"], 40, "first frame")
            first = clock()
            h, v = live()
            require("CONSENT_ACCEPTED" in v["signals"] and "CONNECTED" in v["signals"]
                    and v["size"] == offer["size"], "wrong first frame")
            snapshot(h, v, "frame")
            focus_card()
            sleep(1.2)
            before = counts()
            require(viewer("probe")["ok"], "input probe")
            try:
                wait_for(lambda: all(i > 0 for i in delta(before, counts())), 6, "incomplete input")
            except Incomplete:
                snapshot(*live(), "input_incomplete")
                raise
            wait_for(lambda: viewer("status")["positive"] >= 3, 12, "continuous paint")
            h, v = live()
            snapshot(h, v, "verified_input")
            require(v["lastPaintMs"] in range(3500), "stale paint")
            if mode != "short":
                wait_until(first + 1760)
                previous = key()
                emit("pre_reminder", delivered=previous)
                require(previous == (1, 1), "pre-reminder input")
                h = wait_for(lambda: (s if (s := host("observe"))["reminder"] else None),
                             75, "no actual reminder", .65)
                prompt = clock() - h["reminderAge"]
                snapshot(h, viewer("status"), "reminder")
                sleep(3)
                paused = key()
                emit("probe_while_paused", delivered=paused)
                require(host("observe")["reminder"], "prompt disappeared")
                require(paused == (0, 0), "input delivered during reminder")
                if mode == "renew":
                    require(host("renew")["ok"], "renew action")
                    sleep(1.5)
                    focus_card()
                    resumed = key()
                    emit("probe_after_renewal", delivered=resumed)
                    check_timing(mode, prompt - first, paused, resumed=resumed)
                    wait_until(clock() + 8)
                    h, v = live()
                    require(v["lastPaintMs"] in range(3500), "no paint after renewal")
                    emit("renewed", reminder=round(prompt - first, 2), paused=paused, resumed=resumed)
                else:
                    wait_until(prompt + 290)
                    wait_for(lambda: not host("status")["live"], 22, "still sharing after expiry")
                    expired = clock() - prompt
                    check_timing(mode, prompt - first, paused, expiry=expired)
                    emit("expired", reminder=round(prompt - first, 2), paused=paused,
                         after=round(expired, 2))
            if mode != "expire":
                require(host("stop")["ok"], "stop sharing")
        wait_for(lambda: not host("status")["live"] and not viewer("status")["live"],
                 22, "process exit")
        h, v = host("status"), viewer("status")
        snapshot(h, v, "ended")
        require(invalid(code), "old code still valid")
        emit("revoked", status=404)
    finally:
        clean = []
        for peer in (viewer, host):
            try:
                clean.append(peer("reset").get("clean") is True)
            except Exception:
                clean.append(False)
        emit("reset", viewer=clean[0], host=clean[1])
        require(all(clean), "incomplete cleanup")
