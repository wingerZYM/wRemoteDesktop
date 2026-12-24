"""No desktop or VM. Exercise the two barriers, single-use UI and host clock."""
from copy import deepcopy
import json
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from assisted import Refused, digest
import assisted_pair_ready as ready
from assisted_pair_effort import review_attempt
from field_results import records
import test_assisted_pair as pair


class ReadyTest(unittest.TestCase):
    def setUp(self):
        self.case = pair.PairTest()
        self.addCleanup(self.case.doCleanups)
        self.case.setUp()
        self.host = self.case.host
        self.plan = self.case.plan
        self.entry = digest(Path(ready.__file__))
        self.inbox = self.case.root / "inbox"
        self.inbox.mkdir()
        self.receipt = self.inbox / "ready.json"
        self.bound = self.inbox / "both-bound"
        self.values = dict(role="host", batch=self.plan.data["batch"], plan=self.plan.sha256,
                           prepared=["host", "viewer"], entry=self.entry, transfer="local-pipe")
        self.receipt.write_text(json.dumps(self.values))
        self.pipe = self.enterContext(patch.object(ready, "local_pipe"))
        self.read, self.write = Mock(side_effect=[b"R", b"A", b"R", pair.CODE.encode()]), Mock()
        self.pipe.return_value.__enter__.return_value = self.read, self.write
        self.ui = Mock()
        self.ui.choose.return_value = "host"
        self.host.ui = SimpleNamespace(proc=SimpleNamespace(pid=42))
        self.wrapper = ready.Attended(self.host, self.inbox, "host", self.entry, self.ui)

    def run_role(self, wrapper=None):
        station = wrapper or self.wrapper
        args = SimpleNamespace(role=station.role, authorize=station.role, check=None,
                               client=self.case.client, profile=self.case.profile,
                               plan=self.case.path, output=self.case.root / (station.role+".jsonl"))
        with patch("time.monotonic", side_effect=lambda: station.station.now):
            ready.execute(self.plan, args, station)
        return list(records(args.output))

    def test_pairing_and_scope(self):
        def release(_):
            rows = list(records(self.case.root / (self.wrapper.role+".jsonl")))
            self.assertEqual([r["event"] for r in rows], ["prepared", "bound"])
            self.assertFalse(self.wrapper.station.actions)
            self.bound.write_text(self.plan.sha256)
            (self.inbox/"pipe.txt").write_text(f"{self.wrapper.role}|{self.plan.sha256}|" + "a"*32)

        with patch("time.sleep", side_effect=release):
            host = self.run_role()
            self.ui.present_card.assert_called_once()
            self.assertNotIn("show-code", self.host.actions)
            self.pipe.return_value.__exit__.assert_called_once()
            self.bound.unlink()
            self.ui.choose.return_value = "viewer"
            self.case.viewer.read_code = Mock(side_effect=AssertionError("manual input"))
            self.receipt.write_text(json.dumps(self.values | {"role": "viewer"}))
            self.wrapper = ready.Attended(self.case.viewer, self.inbox, "viewer", self.entry, self.ui)
            viewer = self.run_role()
        self.assertEqual(self.ui.choose.call_count, 2)
        self.assertEqual(self.pipe.call_count, 2)
        self.assertEqual([c.args[0] for c in self.write.call_args_list], [pair.CODE.encode(), b"K", b"K"])
        with self.assertRaisesRegex(Refused, "wrong-transfer"):
            self.wrapper.transfer(Mock())
        self.ui.present_card.assert_called_once()
        self.assertNotIn(pair.CODE, str((host, viewer)))
        self.assertEqual(pair.verify(self.plan, host, viewer)["transport"], "udp")

    def test_no_offer_until_both_prepared_or_if_cancelled(self):
        self.receipt.unlink()
        def cancel(_):
            self.ui.choose.assert_not_called()
            (self.case.root / "cancel").touch()
        with patch("time.sleep", side_effect=cancel), self.assertRaisesRegex(Refused, "local-stop"):
            self.run_role()
        self.ui.choose.assert_not_called()
        self.assertFalse(self.host.actions)

    def test_cancel_does_not_reopen_or_launch(self):
        self.ui.choose.return_value = "cancel"
        with self.assertRaisesRegex(Refused, "not-confirmed"):
            self.run_role()
        with self.assertRaisesRegex(Refused, "already-used"):
            self.wrapper.confirm("host", self.plan, Mock())
        self.ui.choose.assert_called_once()
        self.assertFalse(self.host.actions)
        self.assertTrue(list(records(self.case.root/"host.jsonl"))[-1]["cleaned"])

    def test_wrong_choice_never_binds(self):
        self.ui.choose.return_value = "viewer"
        with self.assertRaisesRegex(Refused, "not-confirmed"):
            self.run_role()
        self.assertFalse(self.host.actions)

    def test_reject_changed_or_partial_readiness(self):
        for change in (dict(role="viewer"), dict(batch="b"*32), dict(plan="c"*64),
                       dict(entry="d"*64), dict(prepared=["host"]), dict(extra="invalid")):
            self.receipt.write_text(json.dumps(self.values | change))
            with self.subTest(change=change), self.assertRaisesRegex(Refused, "wrong-readiness"):
                ready.check_receipt(self.receipt, self.plan, "host", self.entry)
        self.ui.choose.assert_not_called()

    def test_early_release_is_refused(self):
        self.bound.touch()
        with self.assertRaisesRegex(Refused, "premature-release"):
            self.run_role()
        self.ui.choose.assert_not_called()

    def test_guard_rechecks_before_accepting_click(self):
        def lock(*args):
            self.host.check = Mock(side_effect=Refused("desktop-changed"))
            return "host"
        self.ui.choose.side_effect = lock
        with self.assertRaisesRegex(Refused, "desktop-changed"):
            self.run_role()
        self.assertFalse(self.host.actions)

    def test_expiry_while_waiting_for_peer(self):
        with patch("time.sleep", side_effect=lambda _: setattr(self.host, "now", 301)), \
                self.assertRaisesRegex(Refused, "expired"):
            self.run_role()
        self.assertFalse(self.host.actions)
        self.assertTrue(list(records(self.case.root/"host.jsonl"))[-1]["cleaned"])

    def test_stale_peer_release(self):
        with patch("time.sleep", side_effect=lambda _: self.bound.write_text("0"*64)), \
                self.assertRaisesRegex(Refused, "wrong-release"):
            self.run_role()
        self.assertFalse(self.host.actions)

    def test_changed_card_aborts_before_code(self):
        self.ui.present_card.side_effect = Refused("changed-test-card")
        with patch("time.sleep", side_effect=lambda _: self.bound.write_text(self.plan.sha256)), \
                self.assertRaisesRegex(Refused, "changed-test-card"):
            self.run_role()
        self.assertFalse(self.host.actions)
        self.pipe.assert_not_called()
        self.assertTrue(list(records(self.case.root/"host.jsonl"))[-1]["cleaned"])

    def test_wrong_role_or_stale_pipe_fails_before_transfer(self):
        for role, pin in (("host",self.plan.sha256), ("viewer","0"*64)):
            (self.inbox/"pipe.txt").write_text(f"{role}|{pin}|"+"a"*32)
            with self.assertRaisesRegex(Refused, "wrong-pipe"):
                ready.transfer_once(self.inbox, "viewer", self.plan.sha256, Mock())
        self.pipe.assert_not_called()

    def test_malformed_or_unacknowledged_transfer_does_not_retry(self):
        for role, response in (("host",b"X"), ("viewer",b"nondigits")):
            (self.inbox/"pipe.txt").write_text(f"{role}|{self.plan.sha256}|"+"a"*32)
            self.read.side_effect = [b"R", response]
            with self.assertRaises(Refused):
                ready.transfer_once(self.inbox, role, self.plan.sha256, Mock(),
                                    pair.CODE if role=="host" else None)
        self.assertEqual(self.pipe.call_count, 2)
        self.assertEqual(self.pipe.return_value.__exit__.call_count, 2)

    def test_role_and_digest_are_visible(self):
        for role in ("host", "viewer"):
            raw = ready.dialog_template(role, self.plan)
            for value in (self.plan.data["batch"], self.plan.sha256[:32], self.plan.sha256[32:],
                          self.plan.data["end"], "取消", "仅本轮授权 " + role.title()):
                self.assertIn(value.encode("utf-16-le"), raw)


class EffortTest(unittest.TestCase):
    def setUp(self):
        fixture = pair.PairTest()
        self.addCleanup(fixture.doCleanups)
        fixture.setUp()
        self.plan = fixture.plan
        self.reports = dict(plan=self.plan, host=fixture.invoke(fixture.host),
                            viewer=fixture.invoke(fixture.viewer))
        self.marks = [dict(event=event, tick_ms=tick) for tick, event in enumerate(
            ("start", "offline_ok", "uac_request", "elevated", "ready", "both_bound",
             "cleanup", "cleaned", "finished"))]
        for row in self.marks:
            row["tick_ms"] *= 10000
        self.marks[4]["plan"] = self.plan.sha256
        self.notes = dict(plan=self.plan.sha256, extra_prompts=0, reopens=0, manual_folds=0,
                          review_ms=2000, observation_ms=15000)

    def test_no_inferred_savings_or_ordering_of_parallel_steps(self):
        result = review_attempt(self.marks, **self.reports)
        self.assertEqual(result["elapsed_ms"], 80000)
        self.assertEqual(result["recorded_actions"],
                         dict(uac=1, local_choices=2, transfer=1, host_consent=1))
        self.assertIsNone(result["observed_actions"])
        self.assertIsNone(result["target_met"])
        self.assertIsNone(result["savings_ms"])
        self.assertNotIn(self.plan.data["batch"], str(result))
        untimed = self.notes | {"review_ms": None, "observation_ms": None}
        result = review_attempt(self.marks, **self.reports, notes=untimed)
        self.assertIsNone(result["observations"]["observation_ms"])
        self.assertEqual(result["observed_actions"], 5)
        with self.assertRaises(Refused):
            review_attempt(self.marks, **self.reports, notes=untimed | {"manual_folds": None})
        for n in (0, 2):
            result = review_attempt(self.marks, **self.reports, notes=self.notes | {"reopens": n})
            self.assertEqual(result["observed_actions"], 5 + n)
            self.assertEqual(result["target_met"], n == 0)

    def test_abort_at_any_stage(self):
        for index in range(1, 9):
            result = review_attempt(self.marks[:index] + [dict(event="aborted", tick_ms=90000)],
                                    plan=self.plan)
            self.assertEqual(result["outcome"], "aborted")
            self.assertEqual(result["cleaned"], index == 8)
            self.assertIsNone(result["target_met"])
        result = review_attempt(self.marks[:3] + [dict(event="aborted", tick_ms=30000)])
        self.assertEqual(result["uac_wait_ms"], 10000)
        self.assertFalse(result["elevated"])
        self.assertIsNone(result["cleanup_ms"])

    def test_automatic_transfer_requires_one_matching_receipt_after_both_roles(self):
        mark = dict(event="auto_transfer", tick_ms=52000, plan=self.plan.sha256)
        marks = self.marks[:6] + [mark] + self.marks[6:]
        result = review_attempt(marks, **self.reports, notes=self.notes)
        self.assertEqual(result["automatic_transfer_ms"], 2000)
        self.assertEqual(result["observed_actions"], 4)
        self.assertEqual(result["recorded_actions"]["transfer"], 0)
        for bad in (marks[:6] + [mark] + marks[6:],
                    marks[:6] + [mark | {"plan": "0"*64}] + marks[7:],
                    marks[:5] + [mark | {"tick_ms": 49000}] + self.marks[5:]):
            with self.assertRaises(Refused):
                review_attempt(bad, **self.reports, notes=self.notes)

    def test_vm_session_separates_manual_and_automatic_actions(self):
        def mark(event, tick):
            return dict(event=event, tick_ms=tick, plan=self.plan.sha256)
        steps = [self.marks[4], mark("vm_roles", 41000), self.marks[5],
                 mark("auto_transfer", 52000), mark("vm_request", 53000)]
        marks = self.marks[:4] + steps + self.marks[6:]
        result = review_attempt(marks, **self.reports)
        self.assertIsNone(result["observed_actions"])
        self.assertIsNone(result["local_confirmation_ms"])
        self.assertEqual(result["vm_binding_ms"], 9000)
        self.assertEqual(result["vm_request_ms"], 1000)
        self.assertEqual(result["recorded_actions"],
                         dict(uac=1, local_choices=0, transfer=0, host_consent=0))
        self.assertEqual(result["automated_actions"],
                         dict(local_choices=2, transfer=1, host_consent=1))
        reused = self.marks[:2] + [dict(event="session_reused", tick_ms=25000)]
        again = reused + steps + self.marks[6:]
        result = review_attempt(again, **self.reports, notes=self.notes)
        self.assertTrue(result["session_reused"])
        self.assertIsNone(result["uac_wait_ms"])
        self.assertEqual(result["observed_actions"], 0)
        self.assertTrue(result["target_met"])
        for i in range(2, len(again)):
            review_attempt(again[:i] + [dict(event="aborted", tick_ms=90000)], plan=self.plan)
        for bad in (reused + self.marks[4:], marks[:4] + again[2:],
                    marks[:5] + marks[6:], marks[:7] + marks[8:], marks[:8] + marks[9:],
                    marks[:8] + [marks[8] | dict(plan="f"*64)] + marks[9:]):
            with self.assertRaises(Refused):
                review_attempt(bad, **self.reports)

    def test_reject_malformed_clock_or_evidence(self):
        for index in range(len(self.marks)):
            with self.assertRaises(Refused):
                review_attempt(self.marks[:index]+self.marks[index+1:], **self.reports)
        for change in (dict(event="start"), dict(plan="a"*64), dict(tick_ms=0),
                       dict(tick_ms=True), dict(extra="private")):
            marks = deepcopy(self.marks)
            marks[4].update(change)
            with self.assertRaises(Refused):
                review_attempt(marks, **self.reports)
        for change in (dict(plan="a"*64), dict(reopens=True), dict(extra_prompts=-1),
                       dict(observation_ms=80001), dict(secret="unexpected")):
            with self.assertRaises(Refused):
                review_attempt(self.marks, **self.reports, notes=self.notes | change)
        self.reports["host"][-1]["cleaned"] = False
        with self.assertRaises(Refused):
            review_attempt(self.marks, **self.reports)
