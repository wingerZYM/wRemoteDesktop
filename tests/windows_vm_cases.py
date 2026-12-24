"""Fixed Windows guest cases and offline checks. No desktop or VM access."""
from dataclasses import dataclass
import json
from pathlib import Path
import re


@dataclass(frozen=True)
class Case:
    phase: str
    baseline: int
    action: str
    new_role: str = ""

    @property
    def files(self):
        return self.action in ("both", "renew", "expire", "reconnect")

    @property
    def limit(self):
        # A separate time budget for the actual reminder, not the pairing window.
        return {"renew": 2040, "expire": 2340}.get(self.action, 300)

    @property
    def steps(self):
        return {"cancel": 1, "disconnect": 6, "reconnect": 6, "renew": 8,
                "expire": 5, "both": 7}.get(self.action, 4)

    def client(self, role):
        return ("o" if self.new_role and role != self.new_role else "n") + str(self.baseline)

    def permits(self, sender):
        return self.action == "both" or self.action == (
            "send" if sender == self.new_role else "receive")


def tasks():
    result = {}
    for index, baseline in enumerate((159, 138)):
        result["UV"[index]] = tuple(Case("P1", baseline, action)
                                    for action in ("cancel", "disconnect", "reconnect"))
        for side, role in enumerate(("host", "viewer")):
            missing = "receive" if baseline == 159 else "send"
            result["ABCD"[index * 2 + side]] = tuple(
                Case("P2", baseline, mode, role) for mode in (missing, "off", "both"))
        for offset, action in enumerate(("renew", "expire")):
            result["EGIK"[index * 2 + offset]] = (Case("P3", baseline, action),)
    return result


TASKS = tasks()
GROUPS = {"short": "UVABCD", "long": "EGIK", "all": "UVABCDEGIK",
          "p1": "UV", "p2": "ABCD", "p3": "EGIK"}


# Signed deltas at the synthetic control, in order. Zero and out-of-canvas
# events sent by the Viewer must not produce any additional Host messages.
WHEEL_SAMPLES = [[axis, delta] for axis in ("v", "h") for delta in (120, -120, 60, -60)]


def review(case, host, viewer, *, input_regression=False):
    """Report each missing observation. A one-sided success cannot prove delivery."""
    issues = []

    def check(label, valid):
        if not valid:
            issues.append(label)

    def fields(row, names):
        for key in names.split():
            check(("host." if row is host else "viewer.") + key, row.get(key) == 1)

    for role, row in (("host", host), ("viewer", viewer)):
        check(role + ".binary", row.get("binary") == case.client(role))
        check(role + ".action", row.get("action") == case.action)
        check(role + ".error", "error" not in row)
        fields(row, "exit")
    fields(host, "prompt oldInvalid")
    if case.phase == "P1":
        fields(viewer, "sameWindow")
        if case.action == "cancel":
            fields(viewer, "cancelled")
            for row in host, viewer:
                check("no-share", not any(row.get(k) for k in
                                          ("accepted", "connected", "draws", "frame", "ice")))
            return issues
    for row in host, viewer:
        check("udp", row.get("ice") == "udp")
    fields(viewer, "frame")
    draws = viewer.get("draws")
    check("fresh-paint", isinstance(draws, list) and len(draws) == 2 and
          all(type(v) is int and v > 0 for v in draws))
    if case.phase == "P1":
        fields(host, "accepted muted chat offer withdrawn clean")
        fields(viewer, "activeZip privatePreview chat sentFile withdrawn")
        if case.action == "disconnect":
            fields(host, "right drag wheel shortcut released")
            fields(viewer, "gestures disconnect endedZip")
            if input_regression or "fileProbes" in host or "fileProbes" in viewer:
                check("file-input", host.get("fileProbes") == [0, 1, 1, 1, 1] and
                      viewer.get("fileProbes") == [1] * 5)
            # Older reports observed only a single vertical detent.
            if input_regression or "wheelSamples" in host or "wheelSamples" in viewer:
                check("wheel-sequence", host.get("wheelSamples") ==
                      viewer.get("wheelSamples") == WHEEL_SAMPLES)
        else:
            fields(host, "stop")
            fields(viewer, "newSnapshot")
    else:
        fields(host, "connected stop" if case.action != "expire" else "connected expired")
        fields(viewer, "connected accepted")
        fields(host, "revoked")
    if case.phase == "P2":
        for role, row, other in (("host", host, viewer), ("viewer", viewer, host)):
            fields(row, "copy chat")
            check(role + ".files", row.get("files") == int(case.files))
            check(role + ".clipboard", other.get("clip") == (
                "received" if case.permits(role) else "unchanged"))
        if case.files:
            # 2.3.8 has no chat preference. It always reveals the window.
            check("host.text-presentation", host.get("unread") == int(case.new_role == "host"))
            fields(host, "offer withdrawn clean returned")
            fields(viewer, "sentFile withdrawn returned")
    if case.phase == "P3":
        fields(viewer, "sentFile")
        fields(host, "offer clean")
        check("reminder", 1795000 <= host.get("promptMs", -1) <= 1810000)
        delay = host.get("enableMs", -1)
        check("activation", 1500 <= delay <= 3000 if case.baseline == 159 else 0 <= delay <= 500)
        expected = ["baseline", "file", "overlap"]
        if case.action == "renew":
            expected += ["file" if case.baseline == 159 else "reminder", "resumed"]
            fields(host, "renewed withdrawn")
            fields(viewer, "withdrawn")
        else:
            expected.append("grace")
            check("expiry", 295000 <= host.get("expiryMs", -1) <= 315000)
            fields(viewer, "expired")
        check("probes", viewer.get("sent") == expected)
        check("canvas-focus", viewer.get("focused") == [1] * len(expected))
        check("chat-focus", host.get("chatActive") == [0] * len(expected))
        if case.action == "renew":
            if input_regression or "panelProbes" in host or "panelProbes" in viewer:
                check("panel-recovery", host.get("panelProbes") ==
                      viewer.get("panelProbes") == [1, 1])
            check("confirmed-recovery", viewer.get("recheckFocus") == 1 and
                  host.get("lateInput") == 0 and host.get("recheckKeys") == 1)
        else:
            check("natural-expiry", not any(host.get(k) for k in ("stop", "renewed", "withdrawn"))
                  and not viewer.get("withdrawn"))
        check("input", host.get("received") == [
            int(step in ("baseline", "resumed")) for step in expected])
        for role, row in (("host", host), ("viewer", viewer)):
            samples = row.get("resources", [])
            check(role + ".resources", isinstance(samples, list) and len(samples) >= 7 and
                  all(isinstance(s, list) and len(s) == 3 and
                      all(type(v) is int and v > 0 for v in s) for s in samples)
                  and all(0 < b[0] - a[0] <= 315 for a, b in zip(samples, samples[1:]))
                  and samples[0][0] < 60
                  and (1795 if case.action == "renew" else 2090) <= samples[-1][0] <= case.limit)
    return issues


FLAGS = frozenset("""
    accepted activeZip audioRefused cancelled chat clean connected copy disconnect drag
    endedZip exit expired files frame gestures muted newSnapshot offer oldInvalid privatePreview
    prompt released renewed restored returned revoked right sameWindow sentFile shortcut stop
    unread wheel withdrawn
""".split())
VALUES = {
    "binary": {"n138", "n159", "o138", "o159"},
    "action": {c.action for cases in TASKS.values() for c in cases},
    "source": {"assisted"},
    "clip": {"received", "unchanged", "other"},
    "ice": {"udp", "tcp"},
}


def valid_field(name, value):
    def count(n):
        return type(n) is int and 0 <= n <= 2**31 - 1

    if name in FLAGS:
        return count(value) and value <= 1
    if name in VALUES:
        return isinstance(value, str) and value in VALUES[name]
    if name in ("case", "promptMs", "enableMs", "expiryMs", "lateInput", "recheckFocus", "recheckKeys"):
        return count(value)
    if not isinstance(value, list):
        return False
    if name == "wheelSamples":
        return len(value) <= 16 and all(
            isinstance(pair, list) and len(pair) == 2 and pair[0] in ("v", "h")
            and type(pair[1]) is int and -32768 <= pair[1] <= 32767 for pair in value)
    if name == "panelProbes":
        return len(value) == 2 and all(count(n) for n in value)
    if name == "noForeground":
        return len(value) <= 5 and all(count(n) and n <= 1 for n in value)
    if name in ("fileProbes", "draws", "received", "focused", "chatActive"):
        return len(value) <= 5 and all(count(n) for n in value)
    if name == "sent":
        return len(value) <= 5 and all(v in ("baseline", "file", "overlap", "reminder",
                                             "resumed", "grace") for v in value)
    return name == "resources" and len(value) <= 16 and all(
        isinstance(row, list) and len(row) == 3 and all(count(n) for n in row) for row in value)


def read_rows(path):
    raw = Path(path).read_bytes()
    if not raw.endswith(b"\n") or len(raw) > 65536 or re.search(rb"\d{12}|RDS[12]|RDI[12]", raw):
        raise ValueError("invalid report")

    def unique(pairs):
        result = dict(pairs)
        if len(result) != len(pairs):
            raise ValueError("duplicate field")
        return result

    rows = [json.loads(line, object_pairs_hook=unique) for line in raw.splitlines()]
    for row in rows:
        if not isinstance(row, dict) or not all(valid_field(k, v) for k, v in row.items()):
            raise ValueError("invalid metric")
    return rows


def review_pair(task, host, viewer, *, input_regression=False):
    cases = TASKS[task]
    if input_regression and not any(c.action in ("disconnect", "renew") for c in cases):
        raise ValueError("no input regression in task")
    for rows in (host, viewer):
        if len(rows) != len(cases) + 1 or rows[-1] != {"restored": 1, "source": "assisted"}:
            raise ValueError("incomplete task")
        if [row.get("case") for row in rows[:-1]] != list(range(1, len(cases) + 1)):
            raise ValueError("case mismatch")
    return [review(case, host[i], viewer[i], input_regression=input_regression)
            for i, case in enumerate(cases)]
