import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from h264_send_budget import audit, budget, headroom, observations


def sample(ms, encoded=0, primary=0, **extra):
    values = dict(schema=1, elapsed_ms=ms, route_epoch=1, encoder_epoch=1, streams=1,
                  adaptive_epoch=1, encoder_codec="H264", encoder_backend="hardware",
                  sample_ms=1000, encoded_bytes=encoded, encoded_frames=int(encoded > 0),
                  key_frames=0, primary_bytes=primary, retry_bytes=0, nack_delta=0, pli_delta=0)
    values.update(extra)
    return values


class SendBudgetTest(unittest.TestCase):
    def setUp(self):
        # The second interval begins with 60 KB pending and ends with 20 KB.
        self.samples = [sample(0), sample(1000, 100000, 40000, key_frames=1),
                        sample(2000, 0, 40000, retry_bytes=6000)]

    def test_two_sided_queue_and_retries(self):
        result = audit(self.samples, 2000, 4150, 354)
        self.assertEqual(result["sample"]["state"], "backlogged")
        self.assertEqual(result["sample"]["retry_bytes"], 6000)
        self.assertEqual(result["rate_bps"], 320000)
        self.assertEqual(result["allocation_bytes"], 88500)
        self.assertEqual(result["budget_bytes"], 60000)

    def test_building_and_draining(self):
        result = audit(self.samples, 1000, 3150, 354)
        self.assertEqual(result["reason"], "allocation")
        self.assertEqual(result["sample"]["state"], "building")
        self.assertEqual(result["budget_bytes"], 28500)
        result = audit(self.samples + [sample(3000, 0, 20000)], 3000, 5150, 354)
        self.assertEqual(result["sample"]["queue_end_bytes"], 0)
        self.assertEqual(result["budget_bytes"], 88500)

    def test_idle_does_not_measure_capacity(self):
        result = audit([sample(0), sample(1000)], 1000, 3150, 354)
        self.assertEqual(result["sample"]["state"], "idle")
        self.assertEqual(result["budget_bytes"], 88500)
        result = audit(self.samples + [sample(3000)], 3000, 5150, 354)
        self.assertEqual(result["reason"], "uncertain")
        self.assertIsNone(result["budget_bytes"])

    def test_retry_only_while_backlogged(self):
        result = audit(self.samples + [sample(3000, retry_bytes=50000)], 3000, 5150, 354)
        self.assertEqual(result["reason"], "primary")
        self.assertEqual(result["budget_bytes"], 0)

    def test_never_increase_allocation_or_credit_time_between_reports(self):
        result = audit(self.samples, 2600, 4750, 216, pending_bytes=5000)
        self.assertEqual(result["rate_bps"], 216000)
        self.assertEqual(result["budget_bytes"], 29000)
        self.assertEqual(audit(self.samples, 2600, 2700, 354)["budget_bytes"], 0)

    def test_reset_rejects_cross_boundary_sample(self):
        for changes in (dict(adaptive_epoch=2), dict(route_epoch=2), dict(encoder_epoch=2),
                        dict(width=2048), dict(encoder_codec="AV1"), dict(streams=2),
                        dict(encoder_backend="software"), dict(sample_ms=999)):
            with self.subTest(changes=changes):
                rows = self.samples + [sample(3000, 11000, 1000, **changes)]
                self.assertIsNone(audit(rows, 3000, 4000, 354)["budget_bytes"])
        rows = self.samples + [sample(3000, route_epoch=2), sample(4000, route_epoch=2)]
        self.assertEqual(audit(rows, 4000, 6150, 354)["budget_bytes"], 88500)

    def test_contiguous_sample_duration(self):
        for ms in (499, 1501):
            self.assertIsNone(audit([sample(0), sample(ms, sample_ms=ms)],
                                    ms, 4000, 354)["budget_bytes"])
        rows = self.samples[:2] + [sample(1750, 0, 30000, sample_ms=750)]
        self.assertEqual(audit(rows, 1750, 5000, 354)["rate_bps"], 320000)

    def test_age_and_causality(self):
        self.assertIsNone(audit([], 1000, 5000, 354)["budget_bytes"])
        self.assertEqual(audit(self.samples, 3250, 5000, 354)["reason"], "primary")
        self.assertEqual(audit(self.samples, 3251, 5000, 354)["reason"], "stale")
        self.assertEqual(audit(self.samples, 1999, 5000, 354),
                         audit(self.samples[:2], 1999, 5000, 354))
        with self.assertRaises(ValueError):
            budget(list(observations(self.samples))[-1], 1999, 5000, 354)

    def test_drift_and_threshold(self):
        rows = [sample(0)] + [sample(i * 1000, 1700, 1000) for i in range(1, 7)]
        samples = list(observations(rows))
        self.assertEqual(samples[-1]["queue_end_bytes"], 2100)
        self.assertEqual(samples[-1]["queue_start_bytes"], 1400)
        self.assertEqual(samples[-1]["state"], "building")
        rows = [sample(0), sample(1000, 2500, 452), sample(2000, 4000, 2000)]
        self.assertEqual(audit(rows, 2000, 4000, 354)["reason"], "allocation")

    def test_key_flush_is_a_scenario_only(self):
        for old_key in (0, 1):
            rows = [sample(0), sample(1000, 96000, 48000, key_frames=old_key),
                    sample(2000, 36000, 36000, key_frames=1, rtp_packets_sent=36,
                           rtp_send_delay_us=15330000)]
            result = audit(rows, 2000, 4150, 354, release_on_drain=True)
            x = result["sample"]
            self.assertEqual(x["queue_end_bytes"], 48000)
            self.assertEqual(x["queue_if_flushed_bytes"], 0)
            self.assertEqual(x["mean_delay_us"], 425833)
            self.assertEqual(result["budget_bytes"], 24000)
            rows[-1]["primary_bytes"] = 20000
            self.assertEqual(list(observations(rows))[-1]["queue_if_flushed_bytes"], 16000)
            rows[-1]["encoded_frames"] = 2
            self.assertEqual(list(observations(rows))[-1]["queue_if_flushed_bytes"], 0)

    def test_expiring_a_burst_is_not_delivery(self):
        rows = [sample(i * 500, encoded, primary, sample_ms=500)
                for i, (encoded, primary) in enumerate(
                    [(0, 0), (96000, 24000), (0, 24000), (36000, 27000), (0, 22000)])]
        last = list(observations(rows))[-1]
        self.assertEqual(last["window_expired_bytes"], 35000)
        self.assertEqual(last["queue_end_bytes"], 0)
        self.assertFalse(last["recovering"])

    def test_experimental_release_still_charges_debt(self):
        rows = [sample(0), sample(1000, 120000, 30000), sample(2000, 0, 30000),
                sample(3000, 1000, 40000)]
        self.assertEqual(audit(rows, 3000, 5150, 354)["budget_bytes"], 59000)
        result = audit(rows, 3000, 5150, 354, release_on_drain=True)
        self.assertEqual(result["reason"], "draining")
        self.assertEqual(result["budget_bytes"], 67500)
        self.assertEqual(audit(rows, 3000, 5150, 300, release_on_drain=True)["reason"],
                         "allocation")
        self.assertEqual(audit(rows, 4251, 5150, 354, release_on_drain=True)["reason"],
                         "stale")
        for primary, expected in [(34499, False), (34500, True)]:
            rows[-1]["primary_bytes"] = primary
            self.assertEqual(list(observations(rows))[-1]["recovering"], expected)
        for i in (2, 3):
            for field in ("retry_bytes", "nack_delta", "pli_delta", "key_frames"):
                changed = list(rows)
                changed[i] = dict(rows[i], encoded_frames=1, encoded_bytes=1000,
                                  **{field: 1})
                self.assertFalse(list(observations(changed))[-1]["recovering"])

    def test_recheck_debits_elapsed_time_and_credits_only_sent_payload(self):
        rows = [sample(0), sample(1000, 120000, 30000), sample(2000, 0, 30000),
                sample(3000, 1000, 35000), sample(3500, 0, 22125, sample_ms=500)]
        result = audit(rows, 3000, 5150, 354, retry_ms=3550)
        retry = result.pop("retry")
        self.assertEqual(result, audit(rows[:4], 3000, 5150, 354))
        self.assertEqual(result["budget_bytes"], 44000)
        self.assertEqual(list(observations(rows))[-1]["queue_end_bytes"], 0)
        self.assertEqual(retry["queue_end_bytes"], 3875)
        self.assertEqual(retry["rate_bps"], 280000)
        self.assertEqual(retry["budget_bytes"], 46875)
        rows[-1]["primary_bytes"] = 15000
        retry = audit(rows, 3000, 5150, 354, retry_ms=3550)["retry"]
        self.assertEqual(retry["rate_bps"], 240000)
        self.assertEqual(retry["budget_bytes"], 32500)
        rows.append(sample(4000, 0, 11000, sample_ms=500))
        retry = audit(rows, 3000, 5150, 354, retry_ms=4100)["retry"]
        self.assertEqual(retry["queue_end_bytes"], 0)
        self.assertEqual(retry["rate_bps"], 240000)

    def test_recheck_rejects_unreliable_measurements(self):
        initial = [sample(0), sample(1000, 100000, 40000), sample(2000, 0, 40000)]
        def retry(extra=(), **kwargs):
            return audit(initial + list(extra), 2000, 4150, 354, retry_ms=2550, **kwargs)["retry"]
        self.assertEqual(retry()["reason"], "no-fresh-report")
        self.assertEqual(retry([sample(2551, 0, 18000, sample_ms=551)]), retry())
        fresh = sample(2550, 0, 18000, sample_ms=550)
        self.assertEqual(retry([fresh])["budget_bytes"], 56000)
        self.assertIsNone(retry([fresh], pending_bytes=500)["budget_bytes"])
        for changes in (dict(retry_bytes=100), dict(pli_delta=1), dict(nack_delta=1),
                        dict(encoded_frames=1), dict(encoded_bytes=1), dict(primary_bytes=0),
                        dict(route_epoch=2), dict(encoder_epoch=2), dict(adaptive_epoch=2),
                        dict(sample_ms=500), dict(streams=2)):
            with self.subTest(changes=changes):
                self.assertIsNone(retry([dict(fresh, **changes)])["budget_bytes"])
        self.assertIsNone(audit([], 2000, 4150, 354, retry_ms=2550)["retry"]["budget_bytes"])
        self.assertIsNone(audit(self.samples + [fresh], 2000, 4150, 354,
                                retry_ms=2550)["retry"]["budget_bytes"])

    def test_recheck_window_and_incompatible_options(self):
        for retry in (2549, 4150):
            with self.assertRaises(ValueError):
                audit(self.samples, 2000, 4150, 354, retry_ms=retry)
        with self.assertRaises(ValueError):
            audit(self.samples, 2000, 4150, 354, retry_ms=2550, release_on_drain=True)

    def test_retry_cli_keeps_the_original_decision(self):
        rows = [sample(0), sample(1000, 100000, 40000), sample(2000, 0, 40000),
                sample(2550, 0, 18000, sample_ms=550), sample(3550, 20000, 0)]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "video_samples.jsonl"
            path.write_text("".join(json.dumps(row) + "\n" for row in rows))
            tool = Path(__file__).with_name("h264_send_budget.py")
            output = subprocess.check_output([sys.executable, "-B", str(tool), str(path),
                                              "--at-ms", "2000", "--deadline-ms", "4150",
                                              "--allocation-kbps", "354", "--retry-ms", "2550",
                                              "--candidate-bytes", "50000", "--drop-percent", "10"])
        result = json.loads(output)
        self.assertEqual(result["budget_bytes"], 60000)
        self.assertEqual(result["retry"]["budget_bytes"], 56000)
        self.assertNotIn("headroom", result)
        self.assertEqual(result["retry"]["headroom"]["budget_after_drop"], 50200)

    def test_drop_uses_total_debt_and_rounds_conservatively(self):
        # 320 kbit/s for 2 s at 90% leaves exactly 72,000 bytes,
        # including 20,000 still queued and 1,000 not yet sampled.
        result = audit(self.samples, 2000, 4150, 354, pending_bytes=1000,
                       candidate_bytes=51000, drop_percent=10)
        self.assertEqual(result["budget_bytes"], 59000)
        self.assertEqual(result["headroom"], dict(
            room_ms=2000, queued_bytes=21000, candidate_bytes=51000,
            minimum_bps=288000, margin_permille=100, drop_percent=10,
            budget_after_drop=51000, fits_after_drop=True))
        above = headroom(320000, 2000, 21000, 51001, 10)
        self.assertFalse(above["fits_after_drop"])
        self.assertEqual(above["margin_permille"], 99)
        self.assertEqual(headroom(3, 3000, 0, 1, 0)["minimum_bps"], 3)
        self.assertEqual(headroom(8000, 2000, 0, 2001, 0)["margin_permille"], -1)

    def test_drop_uses_only_confirmed_retry_and_final_prediction(self):
        rows = [sample(0), sample(1000, 100000, 40000), sample(2000, 0, 40000)]
        options = dict(retry_ms=2550, candidate_bytes=50000, drop_percent=10)
        missing = audit(rows, 2000, 4150, 354, **options)
        self.assertNotIn("headroom", missing)
        self.assertIsNone(missing["retry"]["headroom"])
        rows.append(sample(2550, 0, 18000, sample_ms=550))
        check = audit(rows, 2000, 4150, 354, **options)["retry"]
        self.assertEqual(check["headroom"], headroom(320000, 1450, 2000, 50000, 10))
        self.assertEqual(check["headroom"]["budget_after_drop"], 50200)
        self.assertTrue(check["headroom"]["fits_after_drop"])

    def test_drop_distinguishes_missing_from_exhausted(self):
        self.assertIsNone(audit([], 2000, 4150, 354, candidate_bytes=1)["headroom"])
        for rate, time in [(320000, 0), (0, 2000)]:
            data = headroom(rate, time, 0, 1, 0)
            self.assertIsNone(data["margin_permille"])
            self.assertEqual(data["budget_after_drop"], 0)
            self.assertFalse(data["fits_after_drop"])
        self.assertIsNone(headroom(320000, 0, 0, 1, 0)["minimum_bps"])
        self.assertFalse(headroom(320000, 1, 0, 1, 100)["fits_after_drop"])

    def test_invalid_drop(self):
        for options in (dict(drop_percent=10), dict(candidate_bytes=0),
                        dict(candidate_bytes=1, drop_percent=101),
                        dict(candidate_bytes=1, drop_percent=-1)):
            with self.subTest(options=options), self.assertRaises(ValueError):
                audit([], 2000, 4150, 354, **options)

    def test_invalid_budget(self):
        for args in ((-1, 100, 10), (1, 1, 10), (2, 1, 10), (1, 10, 0)):
            with self.assertRaises(ValueError):
                audit([], *args)
        for values in (dict(reserve_ms=-1), dict(pending_bytes=-1)):
            with self.assertRaises(ValueError):
                audit([], 1, 10, 10, **values)

    def test_host_log_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "host.log"
            path.write_text("".join("VIDEO_SAMPLE " + json.dumps(r) + "\n" for r in self.samples))
            tool = Path(__file__).with_name("h264_send_budget.py")
            output = subprocess.check_output([sys.executable, "-B", str(tool), str(path),
                                              "--at-ms", "2000", "--deadline-ms", "4150",
                                              "--allocation-kbps", "354", "--pending-bytes", "9"])
        self.assertEqual(json.loads(output)["budget_bytes"], 59991)


if __name__ == "__main__":
    unittest.main()
