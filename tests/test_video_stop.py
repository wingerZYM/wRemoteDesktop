"""Synthetic marker and lossless crop checks, independent of the desktop."""
import json
import tempfile
import unittest
from pathlib import Path

import replay_video
from video_stop import SAMPLES, host_timeline, measure


def crop(w=16, blank=False, invert=False):
    # Only the left 8x8 tile is text. Flat background must not inflate SSIM.
    row = bytes(255 * ((x % 2) ^ invert) if x < 8 and not blank else 0
                for x in range(w) for _ in range(3))
    return f"P6\n{w} 8\n255\n".encode() + row * 8


class StopTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.run_dir = root / "run"
        self.run_dir.mkdir()
        self.ref = root / "ref.ppm"
        self.ref.write_bytes(crop())
        self.log = root / "run.log"
        self.log.write_text("1 SHAPE/PAGE stop\n2 SHAPE/PAGE scroll\n"
                            "5 SHAPE/PAGE stop\n5.3 STOPACK\n" +
                            "".join(f"{5.3 + ms / 1000} CMD sample{ms}\n" for ms in SAMPLES))
        for ms in SAMPLES:
            (self.run_dir / f"sample{ms}.ppm").write_bytes(crop())

    def check(self, reads):
        (self.run_dir / "frames.csv").write_text("utc,source_ms_low24\n" + reads)
        return measure(self.run_dir, self.ref, 17)

    def test_first_seen_and_sample_clocks(self):
        result = self.check("4.9,12\n6.2,12\n6.4,17\n8.29,17\n11.25,17\n15.26,17\n")
        self.assertEqual(result["first_ms"], 1400)
        self.assertEqual(result["endpoint"], "arrived")
        samples = result["samples"]
        self.assertEqual(samples["1000"]["status"], "unconfirmed")
        self.assertIsNone(samples["1000"]["ssim"])
        for ms in ("3000", "6000", "10000"):
            self.assertEqual(samples[ms]["blocks"], 1)
            self.assertAlmostEqual(samples[ms]["ssim"], 1)

    def test_missed_or_replaced_endpoint(self):
        missing = self.check("6.25,16\n8.27,\n15.28,16\n")
        self.assertEqual(missing["endpoint"], "missing")
        self.assertIsNone(missing["first_ms"])
        self.assertTrue(all(s["ssim"] is None for s in missing["samples"].values()))
        replaced = self.check("6.25,17\n15.28,16\n")
        self.assertEqual(replaced["endpoint"], "replaced")
        self.assertIsNone(replaced["samples"]["10000"]["ssim"])

    def test_stripe_checks_and_age_boundary(self):
        # ID 17 with one damaged checksum or complement, then a valid read.
        (self.run_dir / "frames.csv").write_text(
            "utc,stripe_hex\n6.1,aad30000114ab465\n6.2,aad30000114bb565\n"
            "8.2,aad30000114bb465\n11.199,aad30000114bb465\n")
        result = measure(self.run_dir, self.ref, 17)
        self.assertEqual(result["first_ms"], 3200)
        self.assertEqual(result["marker_reads"], 2)
        self.assertEqual(result["samples"]["3000"]["status"], "scored")
        self.assertEqual(result["samples"]["6000"]["status"], "stale")

    def test_missing_late_and_stale(self):
        (self.run_dir / "sample1000.ppm").unlink()
        self.log.write_text(self.log.read_text().replace("8.3 CMD", "8.6 CMD"))
        (self.run_dir / "sample10000.ppm").write_bytes(crop(invert=True))
        samples = self.check("6.26,17\n8.59,17\n15.29,17\n")["samples"]
        self.assertEqual(samples["1000"]["status"], "missing")
        self.assertEqual(samples["3000"]["status"], "mistimed")
        self.assertEqual(samples["6000"]["status"], "stale")
        self.assertLess(samples["10000"]["ssim"], 0)

    def test_invalid_timelines(self):
        for reads in ("4.9,17\n6.2,17\n", "6,17\n5,16\n", "nan,17\n", "6,16777216\n"):
            with self.subTest(reads=reads), self.assertRaises(ValueError):
                self.check(reads)
        self.log.write_text(self.log.read_text() + "15.4 CMD sample10000\n")
        with self.assertRaises(ValueError):
            self.check("6,17\n")

    def test_invalid_crops(self):
        for data in (crop(8), crop()[:-1], crop() + b"x", b"wrong header"):
            (self.run_dir / "sample1000.ppm").write_bytes(data)
            with self.assertRaises(ValueError):
                self.check("6.29,17\n")
        (self.run_dir / "sample1000.ppm").write_bytes(crop())
        self.ref.write_bytes(crop(blank=True))
        with self.assertRaisesRegex(ValueError, "no text"):
            self.check("6.29,17\n")

    def test_late_frames_and_repeated_feedback(self):
        rows = [dict(state="active", streams=1, elapsed_ms=i * 1000, sample_ms=1000,
                     refined_frames=4 if i < 9 else 6, feedback_sequence=i,
                     visible=1, painted_frames=1, primary_bytes=0, encoded_bytes=0)
                for i in range(15)]
        rows[9].update(encoded_bytes=131313, primary_bytes=34451, feedback_sequence=8)
        rows[10].update(primary_bytes=75558)
        rows[11].update(primary_bytes=27231, encoded_bytes=2316, painted_frames=0)
        rows[12].update(painted_frames=2)
        after = host_timeline(rows, 0)
        self.assertEqual(len(after), 12)
        self.assertEqual(after[8]["refined_frames"], 2)
        self.assertIsNone(after[8]["h264_refine_sent"])
        self.assertIsNone(after[8]["h264_budget_limited"])
        self.assertIsNone(after[8]["painted_frames"])
        self.assertEqual(after[9]["primary_bytes"], 75558)
        self.assertEqual(after[10]["painted_frames"], 0)
        self.assertEqual(after[11]["painted_frames"], 2)

    def test_stop_origin_uses_host_clock_and_can_span_samples(self):
        path = self.run_dir / "host.log"
        rows = [dict(schema=1, streams=1, elapsed_ms=i * 1000, sample_ms=1000,
                     route_epoch=1, encoder_epoch=2, encoded_bytes=0, encoded_frames=0,
                     key_frames=0, primary_bytes=0, retry_bytes=0, nack_delta=0, pli_delta=0)
                for i in range(5)]
        rows[3].update(h264_stop_arm_ms=1990, h264_stop_input_ms=2600,
                       source_previous_ms=490, source_changed_ms=523, source_quiet_ms=556)
        path.write_text("".join("VIDEO_SAMPLE " + json.dumps(r) + "\n" for r in rows))
        after = host_timeline(list(replay_video.replay(replay_video.records(path))), 500)
        self.assertEqual(after[2]["stop_origin"],
                         dict(arm_ms=1490, input_ms=2100, dispatch_ms=610))
        self.assertEqual(after[2]["source_stop"],
                         dict(detection_ms=1467, input_ms=2077, from_previous_ms=2110,
                              from_quiet_ms=2044, error_ms=-23, ack_in_window=True))
        self.assertNotIn("stop_origin", after[3])
        self.assertNotIn("source_stop", after[3])
        self.assertEqual(after[2]["key_frames"], 0)

    def test_source_window_is_not_a_bound(self):
        first = dict(elapsed_ms=0, state="baseline", streams=1)
        row = dict(elapsed_ms=2000, state="active", streams=1,
                   h264_stop_arm_ms=1000, h264_stop_input_ms=1100,
                   source_previous_ms=100, source_changed_ms=350, source_quiet_ms=450)
        item, = host_timeline([first, row], 500)
        self.assertEqual(item["source_stop"]["error_ms"], 150)
        self.assertFalse(item["source_stop"]["ack_in_window"])
        self.assertEqual(item["source_stop"]["input_ms"],
                         item["source_stop"]["detection_ms"] + item["stop_origin"]["dispatch_ms"])

    def test_invalid_source_does_not_discard_request(self):
        first = dict(elapsed_ms=0, state="baseline", streams=1)
        row = dict(elapsed_ms=7000, state="active", streams=1,
                   h264_stop_arm_ms=600, h264_stop_input_ms=610)
        source = dict(source_previous_ms=300, source_changed_ms=400, source_quiet_ms=500)
        for change in (None, dict(source_previous_ms=None), dict(source_changed_ms=None),
                       dict(source_quiet_ms=None), dict(source_previous_ms=400),
                       dict(source_previous_ms=149), dict(source_changed_ms=500),
                       dict(source_quiet_ms=601), dict(source_quiet_ms=651, h264_stop_arm_ms=700,
                                                      h264_stop_input_ms=710),
                       dict(h264_stop_arm_ms=5401, h264_stop_input_ms=5500)):
            event = row if change is None else {**row, **source, **change}
            item, = host_timeline([first, event], 500)
            self.assertIn("stop_origin", item)
            self.assertNotIn("source_stop", item)

    def test_no_inferred_stop_time(self):
        base = dict(elapsed_ms=1000, streams=1, state="active", adaptive_epoch=2)
        for changes in (dict(state="baseline"), dict(adaptive_epoch=3), dict(streams=2),
                        dict(h264_stop_arm_ms=499), dict(h264_stop_arm_ms=1600),
                        dict(h264_stop_input_ms=3000), dict(h264_stop_input_ms=4001),
                        dict(h264_stop_input_ms=None), dict(h264_stop_arm_ms=None)):
            row = dict(base, elapsed_ms=4000, h264_stop_arm_ms=1000, h264_stop_input_ms=1500)
            row.update(source_previous_ms=485, source_changed_ms=518, source_quiet_ms=551)
            row.update(changes)
            after = host_timeline([dict(base, elapsed_ms=0), base, row], 500)
            self.assertNotIn("stop_origin", after[-1])
            self.assertNotIn("source_stop", after[-1])

    def test_stop_gaps_and_resets(self):
        rows = [dict(state="active", streams=1, elapsed_ms=i * 1000, sample_ms=1000,
                     refined_frames=i, h264_refine_skipped=i, visible=1, feedback_sequence=i,
                     h264_budget_skipped=i, h264_budget_limited=2 * i,
                     h264_recheck_requested=i, h264_recheck_polled=i,
                     h264_recheck_allowed=i, painted_frames=2) for i in range(6)]
        rows[2].update(state="baseline")
        rows[3].update(visible=0, refined_frames=0)
        rows[4].update(streams=2)
        after = host_timeline(rows, 500)
        self.assertEqual(after[0]["end_ms"], 500)
        self.assertEqual(after[0]["h264_refine_skipped"], 1)
        self.assertEqual(after[0]["h264_budget_skipped"], 1)
        self.assertEqual(after[0]["h264_budget_limited"], 2)
        for key in ("h264_recheck_requested", "h264_recheck_polled", "h264_recheck_allowed"):
            self.assertEqual(after[0][key], 1)
            self.assertIsNone(after[1][key])
        self.assertIsNone(after[1]["h264_budget_skipped"])
        self.assertIsNone(after[1]["interval_ms"])
        self.assertIsNone(after[2]["painted_frames"])
        self.assertIsNone(after[2]["refined_frames"])
        self.assertIsNone(after[3]["refined_frames"])
        with self.assertRaises(ValueError):
            host_timeline(rows, 6000)


if __name__ == "__main__":
    unittest.main()
