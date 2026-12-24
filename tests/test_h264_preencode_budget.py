import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from h264_preencode_budget import evaluate


def report(t, primary, audio=0, retry=0, **changes):
    key = int(t >= 5000)
    row = dict(request_ms=t, seen_ms=t + 1, stamp_us=9000000 + t * 1000,
               epoch=1, encoded_bytes=key * 69304, frames=key, keys=key,
               primary_bytes=primary, audio_bytes=audio, retry_bytes=retry,
               available_bps=800000)
    row.update(changes)
    return row


def trial(*rows, **changes):
    args = dict(at_ms=7100, key_bytes=69304, allocation_kbps=385,
                reports=[report(4500, 0), *rows])
    args.update(changes)
    return args


class PreencodeTest(unittest.TestCase):
    def setUp(self):
        self.idle = trial(report(5500, 69401), report(6500, 69401))
        self.busy = trial(report(5500, 11583, 22000),
                          report(6500, 34712, 44000, 1157),
                          report(6950, 46266, 54000, 1157))

    def test_shared_residual_only_charges_competition_once(self):
        r = evaluate(**self.busy)
        self.assertEqual(r["busy_kbps"], 185)
        self.assertEqual(r["residual_kbps"], 617)
        self.assertEqual(r["limit_kbps"], 185)
        self.assertEqual(r["queued_bytes"], 23038)
        self.assertEqual(r["partial_bytes"], 4712)
        self.assertIsNone(r["qp"])

    def test_rtx_does_not_repay_the_key(self):
        self.busy["reports"][-1].update(retry_bytes=20000, available_bps=400000)
        r = evaluate(**self.busy)
        self.assertEqual(r["queued_bytes"], 23038)
        self.assertEqual(r["residual_kbps"], 113)
        self.assertEqual(r["limit_kbps"], 113)

    def test_shared_residual_saturates(self):
        self.busy["reports"][-1]["available_bps"] = 150000
        r = evaluate(**self.busy)
        self.assertEqual(r["limit_kbps"], 0)
        self.assertEqual(r["full_bytes"], 0)
        self.assertIsNone(r["qp"])

    def test_quiet_video_does_not_set_a_zero_rate(self):
        r = evaluate(**self.idle)
        self.assertIsNone(r["busy_kbps"])
        self.assertEqual(r["queued_bytes"], 0)
        self.assertEqual(r["limit_kbps"], 385)
        self.assertEqual(r["qp"], 46)

    def test_keep_busy_ceiling_when_drained(self):
        self.busy["reports"][-1]["primary_bytes"] = 69401
        r = evaluate(**self.busy)
        self.assertEqual(r["limit_kbps"], 185)
        self.assertEqual(r["queued_bytes"], 0)
        self.assertEqual(r["qp"], 48)

    def test_no_progress_on_a_busy_interval(self):
        self.busy["reports"][2]["primary_bytes"] = 11583
        self.assertEqual(evaluate(**self.busy)["limit_kbps"], 0)

    def test_no_future_observation_or_in_flight_credit(self):
        expected = evaluate(**self.busy)
        self.busy["reports"].extend([report(7090, 69401, seen_ms=7101),
                                     report(7500, 69401)])
        self.assertEqual(evaluate(**self.busy), expected)

    def test_age_and_missing_data(self):
        self.assertEqual(evaluate(**dict(self.idle, at_ms=7750))["state"], "measured")
        self.assertEqual(evaluate(**dict(self.idle, at_ms=7751))["state"], "stale")
        self.assertEqual(evaluate(**trial(report(5500, 0)))["state"], "missing")
        self.idle["reports"][-1]["available_bps"] = None
        self.assertEqual(evaluate(**self.idle)["state"], "missing")

    def test_unknown_audio_is_not_silence(self):
        del self.busy["reports"][1]["audio_bytes"]
        self.assertEqual(evaluate(**self.busy)["state"], "missing")

    def test_invalid_timeline(self):
        for change in (dict(epoch=3), dict(seen_ms=6949), dict(request_ms=6550),
                       dict(stamp_us=9000000), dict(primary_bytes=1000),
                       dict(audio_bytes=1), dict(retry_bytes=0)):
            with self.subTest(change=change):
                rows = self.busy["reports"]
                args = dict(self.busy, reports=rows[:-1] + [dict(rows[-1], **change)])
                self.assertEqual(evaluate(**args)["state"], "reset")

    def test_reference_and_payload_contamination(self):
        self.idle["reports"][-1]["primary_bytes"] = 72000
        self.assertEqual(evaluate(**self.idle)["state"], "ambiguous")
        for change in (dict(frames=2), dict(keys=2), dict(encoded_bytes=70000)):
            with self.subTest(change=change):
                rows = self.busy["reports"]
                args = dict(self.busy, reports=rows[:-1] + [dict(rows[-1], **change)])
                self.assertEqual(evaluate(**args)["state"], "reference")

    def test_choose_against_actual_input_time_and_qp(self):
        for rate, qp in ((289, 46), (288, 47), (255, 47), (254, 48),
                         (162, 48), (161, None)):
            with self.subTest(rate=rate):
                self.assertEqual(evaluate(**dict(self.idle, allocation_kbps=rate))["qp"], qp)
        self.assertEqual(evaluate(**dict(self.idle, still_qp=48))["qp"], 48)
        self.assertIsNone(evaluate(**dict(self.idle, still_qp=49))["qp"])
        self.assertEqual(evaluate(**dict(self.idle, at_ms=7699))["qp"], 46)
        self.assertEqual(evaluate(**dict(self.idle, at_ms=7700))["qp"], 47)
        with self.assertRaises(ValueError):
            evaluate(**dict(self.idle, at_ms=8001))

    def test_recheck_changes_partial_level(self):
        args = trial(report(5500, 17358), report(6500, 52046))
        self.assertEqual(evaluate(**args)["qp"], 48)
        args["reports"].append(report(6950, 68262))
        self.assertEqual(evaluate(**args)["qp"], 47)

    def test_replay_cli(self):
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / "trials.jsonl"
            trials = [self.idle, self.busy]
            file.write_text("".join(json.dumps(t) + "\n" for t in trials))
            output = subprocess.check_output([
                sys.executable, "-B", Path(__file__).with_name("h264_preencode_budget.py"),
                file], text=True)
            self.assertEqual([json.loads(s) for s in output.splitlines()],
                             [evaluate(**t) for t in trials])


class ProgressHistoryTest(unittest.TestCase):
    def setUp(self):
        # Primary payloads relative to the last report preceding the IDR.
        self.rows = [report(4516, 0)]
        for t, payload in ((5522, 15045), (6530, 46278), (6984, 60169)):
            self.rows.append(report(t, payload, encoded_bytes=69321))
        self.args = dict(at_ms=7109, allocation_kbps=385, key_bytes=69321,
                         reports=self.rows)
        self.current = dict(encoder=7, width=2048, height=1080, wave=2,
                            replacement=True, key_qp=51, busy=3552, x4=1685, y8=1958)
        self.last = dict(self.current, wave=1, key_bytes=69259, first_qp=46,
                         first_bytes=65013, busy=3548, x4=1785, y8=1944)
        self.progress = dict(epoch=1, frame=1, at_ms=7109, primary_bytes=64802)

    def test_combination_recovers_detail_without_raising_the_rate(self):
        history = dict(reference=self.current, previous=self.last)
        for options in ({}, history, dict(progress=self.progress)):
            self.assertEqual(evaluate(**self.args, **options)["qp"], 48)
        r = evaluate(**self.args, progress=self.progress, **history)
        self.assertTrue(r["progress_used"] and r["history_used"])
        self.assertEqual(r["qp46_bytes"], 67151)
        self.assertEqual(r["limit_kbps"], 244)
        self.assertEqual(r["reported_queue_bytes"], 9152)
        self.assertEqual(r["queued_bytes"], 4519)
        self.assertEqual(r["full_bytes"], 68406)
        self.assertEqual(r["qp"], 46)

    def test_wrong_or_ambiguous_egress_keeps_the_original_debt(self):
        for change in (dict(epoch=2), dict(frame=2), dict(at_ms=6984),
                       dict(at_ms=7110), dict(primary_bytes=60168),
                       dict(primary_bytes=71370), dict(primary_bytes=None)):
            with self.subTest(change=change):
                r = evaluate(**self.args, progress=dict(self.progress, **change))
                self.assertFalse(r["progress_used"])
                self.assertEqual(r["queued_bytes"], 9152)

    def test_primary_packetization_surplus_never_creates_credit(self):
        r = evaluate(**self.args, progress=dict(self.progress, primary_bytes=69418))
        self.assertTrue(r["progress_used"])
        self.assertEqual(r["queued_bytes"], 0)
        self.assertEqual(r["full_bytes"], 2391 * 244 // 8)

    def test_no_reuse_without_an_accepted_matching_previous_delta(self):
        for change in (dict(encoder=8), dict(width=1920), dict(height=1200),
                       dict(wave=0), dict(wave=2), dict(key_qp=50),
                       dict(replacement=False), dict(first_bytes=0),
                       dict(first_qp=47), dict(first_qp=None), dict(key_bytes=80000),
                       dict(busy=4708), dict(x4=1900), dict(y8=1500)):
            with self.subTest(change=change):
                r = evaluate(**self.args, reference=self.current,
                             previous=dict(self.last, **change))
                self.assertFalse(r["history_used"])
                self.assertEqual(r["qp46_bytes"], 86652)

    def test_current_reference_must_also_match(self):
        for change in (dict(replacement=False), dict(key_qp=48), dict(key_bytes=10000),
                       dict(busy=4708), dict(x4=None)):
            r = evaluate(**self.args, reference=dict(self.current, **change),
                         previous=self.last)
            self.assertFalse(r["history_used"])

    def test_history_can_also_raise_cost(self):
        r = evaluate(**self.args, previous=dict(self.last, first_bytes=100000),
                     reference=self.current, progress=self.progress)
        self.assertGreater(r["qp46_bytes"], 100000)
        self.assertEqual(r["qp"], 48)

    def test_never_overrides_the_actual_qp_or_busy_ceiling(self):
        r = evaluate(**self.args, previous=self.last, reference=self.current,
                     progress=self.progress, still_qp=47)
        self.assertEqual(r["qp"], 48)
        self.rows[2]["primary_bytes"] = 15045
        r = evaluate(**self.args, previous=self.last, reference=self.current,
                     progress=self.progress)
        self.assertEqual(r["limit_kbps"], 0)
        self.assertIsNone(r["qp"])

    def test_wait_requires_time_margin_and_confirmed_drain(self):
        self.rows[2]["primary_bytes"] = 69418
        self.rows[3]["primary_bytes"] = 69418
        args = dict(self.args, previous=self.last, reference=self.current,
                    progress=dict(self.progress, primary_bytes=69418),
                    consider_wait=True)
        # At 7109 ms there are 1791 ms left after a retry plus jitter.
        # 305 kbit/s fits the estimate but misses the extra 1200 bytes.
        for rate, wait in ((305, False), (306, True)):
            r = evaluate(**dict(args, allocation_kbps=rate))
            self.assertEqual(r["qp"], 46)
            self.assertEqual(r["can_defer"], wait)
        for change in (dict(previous=None), dict(progress=None),
                       dict(still_qp=47), dict(at_ms=7401)):
            self.assertFalse(evaluate(**dict(args, **change))["can_defer"])
        self.rows[2]["primary_bytes"] = 69000
        self.rows[3]["primary_bytes"] = 69000
        args["progress"]["primary_bytes"] = 69000
        self.assertFalse(evaluate(**args)["can_defer"])

    def test_wait_is_not_a_reservation_or_a_second_retry(self):
        self.rows[2]["primary_bytes"] = 69418
        self.rows[3]["primary_bytes"] = 69418
        args = dict(self.args, previous=self.last, reference=self.current,
                    progress=dict(self.progress, primary_bytes=69418))
        first = evaluate(**args, consider_wait=True)
        self.assertTrue(first["can_defer"])
        self.rows.append(report(7510, 69418, available_bps=170000,
                                encoded_bytes=69321))
        args.update(at_ms=7670, allocation_kbps=first["limit_kbps"])
        args["progress"]["at_ms"] = 7670
        second = evaluate(**args)
        self.assertEqual(second["limit_kbps"], 170)
        self.assertEqual(second["qp"], 48)
        self.assertNotIn("can_defer", second)


if __name__ == "__main__":
    unittest.main()
