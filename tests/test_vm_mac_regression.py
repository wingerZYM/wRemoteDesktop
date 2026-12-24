"""Offline protocol tests. Never start a real desktop or shorten a live timer."""
from datetime import datetime, timedelta
import json
import unittest

from verify_vm_mac_regression import review

from vm_mac_regression import Case, Incomplete, check_timing, plan, run_case


class FakePair:
    def __init__(self, case):
        self.case = case
        self.now = 0
        self.up = False
        self.frame = False
        self.start = None
        self.requests = []
        self.reset = []
        self.log = []
        self.events = {}
        self.renewed = False
        self.no_input = False
        self.no_focus = False
        self.no_paint = False
        self.early = False
        self.invalid = True

    @property
    def age(self):
        return self.now - (self.start or 0)

    def sleep(self, seconds):
        self.now += seconds
        if self.age >= 2100 and not self.renewed:
            self.up = False

    def send(self, name, message):
        op = message.split()[0]
        self.requests.append((name, op))
        host = name == self.case.host
        if op == "reset":
            self.reset.append(name)
            return {"clean": True}
        if op == "ping":
            return {"ready": True, "busy": False}
        if op == "begin":
            if host:
                return {"size": ["1280", "720"], "invite": "123456789012"}
            return {}
        if op == "enter":
            self.up = True
            self.frame = self.early
            return {"sent": True}
        if op in ("status", "observe"):
            signals = ["CONSENT_REQUIRED"]
            if self.frame:
                signals.extend(["CONSENT_ACCEPTED", "CONNECTED"])
            elif not self.up:
                signals.append("CONSENT_DECLINED")
            return {"live": self.up, "size": ["1280", "720"], "frame": self.frame,
                    "card": True, "signals": signals, "positive": 0 if self.no_paint else 5 + int(self.age),
                    "lastPaintMs": 100, "input": dict(self.events),
                    "reminder": self.age >= 1800, "reminderAge": self.age - 1800}
        if op == "grant":
            self.up = self.frame = self.case.mode != "reject"
            self.start = self.now
        elif op == "stop":
            self.up = False
        elif op == "renew":
            self.renewed = True
        elif op in ("probe", "keys"):
            if not self.no_input and (self.age < 1800 or self.renewed):
                keys = (["TARGET_F8_DOWN", "TARGET_F8_UP", "TARGET_K_DOWN", "TARGET_K_UP",
                         "TARGET_CLICK", "SCROLL_UP", "SCROLL_DOWN"] if self.case.host == "win"
                        else ["TEST_F8", "UP_F8", "TEST_K", "UP_K", "TARGET_CLICK", "WHEEL_POSITIVE",
                              "WHEEL_NEGATIVE", "HORIZONTAL_POSITIVE", "HORIZONTAL_NEGATIVE"])
                for key in keys if op == "probe" else keys[:2]:
                    self.events[key] = self.events.get(key, 0) + 1
        elif op == "focus":
            return {"ok": not self.no_focus}
        else:
            raise AssertionError("unexpected action")
        return {"ok": True}

    def record(self, event, **data):
        stamp = datetime(2026, 1, 1) + timedelta(seconds=self.now)
        self.log.append((event, dict(stamp=stamp.isoformat(), **data)))

    def run(self):
        peers = {name: (lambda msg, name=name: self.send(name, msg)) for name in ("win", "mac")}
        run_case(self.case, peers, "RDS1|127.0.0.1|2345|" + "x" * 43, lambda code: self.invalid,
                 self.record,
                 sleep=self.sleep, clock=lambda: self.now)


class RegressionTests(unittest.TestCase):
    def test_directions_and_timers(self):
        cases = list(plan())
        self.assertEqual(len(set(cases)), 16)
        for case in cases:
            with self.subTest(case=case):
                pair = FakePair(case)
                pair.run()
                self.assertEqual(set(pair.reset), {"win", "mac"})
                self.assertNotIn("123456789012", repr(pair.log))
                self.assertNotIn("RDS1", repr(pair.log))
                self.assertEqual((case.host, "renew") in pair.requests, case.mode == "renew")
                self.assertEqual((case.host, "stop") in pair.requests, case.mode in ("renew", "short"))

    def test_missing_observations(self):
        for name in ("early", "no_input", "no_focus", "no_paint", "invalid"):
            with self.subTest(name=name):
                pair = FakePair(Case("159", "win", "short"))
                setattr(pair, name, name != "invalid")
                with self.assertRaises(Incomplete):
                    pair.run()
                self.assertEqual(pair.reset, ["mac", "win"])

    def test_replay(self):
        artifacts = {"fixture": True}
        rows = [{"event": "PREPARED", "source": "assisted", "artifacts": artifacts}]
        for case in plan():
            pair = FakePair(case)
            pair.run()
            label = "-".join((case.version, case.host, case.mode))
            rows.extend(dict(event=name, label=label, source="assisted", **data)
                        for name, data in pair.log)
        rows.append(dict(event="REAPED", guest=True, operator=True, admin=0, source="assisted"))
        rows = json.loads(json.dumps(rows))
        self.assertEqual(len(review(rows, artifacts)), 16)
        for event in ("revoked", "reset", "verified_input", "reminder", "sample", "REAPED"):
            with self.subTest(event=event), self.assertRaises(Incomplete):
                review([row for row in rows if row["event"] != event], artifacts)
        with self.assertRaises(Incomplete):
            review(rows, {})
        index = next(i for i, row in enumerate(rows) if row["event"] == "verified_input")
        with self.assertRaises(Incomplete):
            review(rows[:index] + [dict(event="reset", label=rows[index]["label"],
                                        source="assisted", host=True, viewer=True)] + rows[index:],
                   artifacts)
        partial = dict(source="assisted", label=rows[index]["label"], event="remote_input_delta",
                       counts=[1, 1, 1, 1, 1, 1, 0], stable=True)
        with self.assertRaises(Incomplete):
            review(rows[:index] + [partial] + rows[index:], artifacts)
        stale = json.loads(json.dumps(rows))
        next(row for row in stale if row["event"] == "sample")["viewer"]["lastPaintMs"] = 5000
        with self.assertRaises(Incomplete):
            review(stale, artifacts)
        next(row for row in rows if row["event"] == "expired")["stamp"] = "2026-01-01T00:00:00"
        with self.assertRaises(Incomplete):
            review(rows, artifacts)

    def test_bad_timers(self):
        for age, paused, end in [(5, (0, 0), 300), (1800, (1, 1), 300),
                                 (1800, (0, 0), 230), (1800, (0, 0), 338)]:
            with self.assertRaises(Incomplete):
                check_timing("expire", age, paused, expiry=end)
        with self.assertRaises(Incomplete):
            check_timing("renew", 1800, (0, 0), resumed=(0, 0))

    def test_reject_unknown_scope(self):
        for fields in [("156", "win", "short"), ("138", "other", "expire"),
                       ("138", "mac", "custom")]:
            with self.assertRaises(ValueError):
                Case(*fields)


if __name__ == "__main__":
    unittest.main()
