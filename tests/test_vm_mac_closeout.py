import unittest

from vm_mac_closeout import plan, resource_summary, run_home
from vm_mac_regression import Incomplete


class Driver:
    def __init__(self, change=False, repeat=False):
        self.change = change
        self.repeat = repeat
        self.turn = 0
        self.closed = False

    def __call__(self, op):
        if op == "reset":
            self.closed = True
            return dict(clean=True)
        if op == "home get":
            self.turn += 1
            return dict(invite=str(1 if self.repeat else self.turn) * 12, launcher=1)
        return dict(launcher=2 if self.change and op == "home frame" else 1,
                    ready=True, ok=True, redacted=True, direct_udp=True)


class CloseoutTest(unittest.TestCase):
    def test_matrix(self):
        jobs = [c for v in ("159", "138") for c in plan(v)]
        self.assertEqual(6, sum(c.timer for c in jobs))
        self.assertNotIn(("win", "renew"), [(c.host, c.mode) for c in jobs])
        self.assertEqual(4, sum(c.mode == "home" for c in jobs))

    def run_pair(self, change=False, repeat=False):
        peers = dict(win=Driver(repeat=repeat), mac=Driver(change=change))
        events = []
        try:
            run_home(next(plan("159")), peers, "test", lambda code: True,
                     lambda name, **kw: events.append((name, kw)), sleep=lambda _: None, session_host=False)
        finally:
            self.assertTrue(all(p.closed for p in peers.values()))
        self.assertNotIn("1" * 12, str(events))
        self.assertEqual(3, sum(e[0] == "idle" for e in events))

    def test_reconnect(self):
        self.run_pair()

    def test_repeat_code(self):
        with self.assertRaises(Incomplete):
            self.run_pair(repeat=True)

    def test_replaced_launcher(self):
        with self.assertRaises(Incomplete):
            self.run_pair(change=True)

    def test_trends(self):
        data = [dict(event="sample", seconds=i * 28, resources=dict(
            mac=dict(rssKiB=1024, cpu=0, processes=1),
            win=dict(rssKiB=2048, privateKiB=12, handles=34, cpuMs=i))) for i in range(63)]
        self.assertEqual(62, resource_summary(data)["win"]["cpuMs"]["last"])
        with self.assertRaises(Incomplete):
            resource_summary(data[:57])
        data[5]["resources"]["win"]["handles"] = 0
        with self.assertRaises(Incomplete):
            resource_summary(data)


class LauncherReplayTest(unittest.TestCase):
    def evidence(self, session_host=False):
        from vm_mac_closeout import plan
        rows = []
        class Peer(Driver):
            def __call__(self, op):
                if op.startswith("begin") and "host" in op and "home" not in op:
                    self.turn += 1
                    return dict(invite=str(self.turn) * 12)
                if op == "status":
                    return dict(live=False)
                if op == "home diag":
                    raise RuntimeError("mac home unreachable")
                return super().__call__(op)

        run_home(next(plan("159")), dict(win=Peer(), mac=Peer()), "test", lambda code: True,
                 lambda name, **kw: rows.append(dict(event=name, **kw)),
                 sleep=lambda _: None, session_host=session_host)
        return rows

    def test_scope(self):
        from verify_vm_mac_closeout import review_home
        for direct in (True, False):
            result = review_home(self.evidence(direct))
            self.assertEqual(not direct, result["sameHost"])
            self.assertTrue(result["sameViewer"])
            self.assertFalse(result["preview"]["viewer"])
            self.assertEqual(not direct, "host" in result["preview"])

    def test_wrong_order(self):
        from verify_vm_mac_closeout import review_home
        rows = self.evidence()
        rows[4], rows[5] = rows[5], rows[4]
        with self.assertRaises(Incomplete):
            review_home(rows)

    def test_old_code(self):
        from verify_vm_mac_closeout import review_home
        rows = self.evidence()
        rows[3]["status"] = 200
        with self.assertRaises(Incomplete):
            review_home(rows)


class ExpiryScopeTest(unittest.TestCase):
    def setUp(self):
        from types import SimpleNamespace
        from field_results import Check
        self.catalog = SimpleNamespace(packages={}, checks={}, plan={})
        self.result = dict(cases={}, aborted={})
        for v in ("159", "138"):
            for platform in ("win-x64", "mac-x64", "mac-arm64"):
                self.catalog.packages[v + platform] = dict(baseline=v, platform=platform)
            for host, suffix in (("win", "12"), ("mac", "14")):
                case = v + "-" + suffix
                self.result["cases"][v + "-" + host + "-expire"] = {}
                self.catalog.checks[case] = []
                for mac in ("mac-x64", "mac-arm64"):
                    pair = (v + "win-x64", v + mac)
                    if host == "mac":
                        pair = pair[::-1]
                    self.catalog.checks[case].append(Check(case, "expire-" + mac, *pair, pair))

    def test_intel_only_and_sticky_failures(self):
        from verify_vm_mac_closeout import attach_expiry
        self.catalog.checks["159-12"][0].attempts.append(dict(result="failed"))
        attach_expiry(self.catalog, self.result, "f" * 64)
        for case, (intel, arm) in self.catalog.checks.items():
            self.assertEqual("pending", arm.status)
            self.assertEqual("failed" if case == "159-12" else "passed", intel.status)

    def test_wrong_role_does_not_partially_credit(self):
        from verify_vm_mac_closeout import attach_expiry
        slot = self.catalog.checks["138-14"][0]
        slot.host, slot.viewer = slot.viewer, slot.host
        with self.assertRaises(Incomplete):
            attach_expiry(self.catalog, self.result, "f" * 64)
        self.assertFalse(any(c.attempts for group in self.catalog.checks.values() for c in group))


class BatchTest(unittest.TestCase):
    def setUp(self):
        self.events = [dict(event=name) for name in (
            "PREPARED", "WAIT_UAC", "UAC_CONFIRMED", "GUEST_READY", "OPERATOR_CONNECTED")]
        self.events.append(dict(event="PREFLIGHT", mac=dict(desktop=True),
                                windows=dict(desktop=True, outputs=0, inputs=0)))
        for version in ("159", "138"):
            self.events.append(dict(event="MAC_READY", label=version))
            self.events.extend(dict(event="PASS", label=c.label) for c in plan(version))
            self.events.append(dict(event="BASELINE_DONE", label=version))
        self.events.extend([dict(event="SUITE_END"), dict(event="REAPED")])

    def test_audio_endpoints_and_approval(self):
        from verify_vm_mac_closeout import check_batch
        self.assertEqual(dict(outputs=0, inputs=0), check_batch(self.events))
        del self.events[2]
        with self.assertRaises(Incomplete):
            check_batch(self.events)

    def test_crossed_baselines(self):
        from verify_vm_mac_closeout import check_batch
        self.events[7], self.events[-4] = self.events[-4], self.events[7]
        with self.assertRaises(Incomplete):
            check_batch(self.events)

    def test_unpaired_evidence_is_rejected(self):
        from verify_vm_mac_closeout import replay
        rows = [dict(event="PREPARED", artifacts={}, source="assisted"),
                dict(event="key_both", source="assisted", counts=[0, 0])]
        with self.assertRaises(Incomplete):
            replay(rows, {}, complete=False)


class PreviewTest(unittest.TestCase):
    def setUp(self):
        self.pair = {"mac-x64": "a", "win-x64": "b"}
        self.obs = dict(entry=True, trusted=True, opened=True, session=True, previewButton=True,
                        clean=True, rawLogsOff=True, dismissed=True, route="direct", transport="udp",
                        limit_ok="1", limit_bps="100000000", helpTitle=False, titleEmpty=True,
                        sessionTitle=False)
        self.rows = [dict(source="assisted", event=e, baseline="159", **v) for e, v in [
            ("start", dict(artifacts=self.pair)), ("waiting", {}),
            ("frame", dict(host=dict(live=True, signals=["CONNECTED"], route="direct",
                                     transport="udp"))), ("revoked", dict(status=404)),
            ("menu", dict(observation=self.obs)), ("reset", dict(host=True, viewer=True))]]

    def replay(self):
        from verify_vm_mac_closeout import review_menu
        return review_menu(self.rows, "159", "viewer", self.pair)

    def test_preview_does_not_prove_menu_visibility(self):
        result = self.replay()
        self.assertTrue(result["preview"])
        self.assertFalse(result["helpTitle"])

    def test_one_side_is_insufficient(self):
        self.obs["route"] = ""
        self.assertFalse(self.replay()["directBoth"])

    def test_without_redaction(self):
        self.obs["rawLogsOff"] = False
        with self.assertRaises(Incomplete):
            self.replay()
