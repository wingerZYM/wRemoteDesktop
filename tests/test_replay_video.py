"""Offline fixed-policy replay checks. No browser, driver or network required."""
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

import replay_video as video
from video_recovery import analyze, encoder_activity


def sample(second, **extra):
    values = dict(schema=1, elapsed_ms=second * 1000, route_epoch=1, encoder_epoch=1,
                  streams=1, sample_ms=1000, encoded_bytes=600000, encoded_frames=30,
                  key_frames=0, primary_bytes=500000, retry_bytes=0, nack_delta=0,
                  pli_delta=0, limit_bps=5500000, limit_ok=1, sender_limit_bps=5500000,
                  sender_ok=1, sender_count=1, sender_failures=0, encoder_codec="AV1",
                  encoder_backend="libaom", encoder_request_bps=5200000)
    values.update(extra)
    return values


class ReplayTest(unittest.TestCase):
    def test_ice_selections_are_local_and_independent_of_video_epochs(self):
        def parse(*rows):
            return list(video.parse(json.dumps(row).encode() for row in rows))

        fields = dict(ice_local="host", ice_remote="prflx", ice_generation=1,
                      ice_resolved_remote="relay")
        first, last = parse(sample(1, **fields, candidate_address="private"),
                            sample(2, ice_generation=3, ice_remote="host"))
        self.assertEqual({key: first[key] for key in fields}, fields)
        self.assertNotIn("candidate_address", first)
        self.assertEqual(last["ice_generation"], 3)
        self.assertNotIn("ice_resolved_remote", last)
        for bad in (dict(ice_generation=0), dict(ice_generation=2**32),
                    dict(ice_remote="private"), dict(ice_resolved_remote="prflx")):
            with self.assertRaises(ValueError):
                parse(sample(1, **bad))

    def test_recovery_inputs(self):
        rows = [sample(1, available_bps=3300000, moving=1, encoder_moving=0,
                       capture_moving=1, device_reason="low-rate"), sample(2, moving=1),
                sample(3, streams=2, available_bps=6600000, capture_moving=1)]
        with mock.patch.object(video.subprocess, "run") as run:
            run.return_value.stdout = "".join(
                f'{r["elapsed_ms"]} stable 3300000\n' for r in rows)
            list(video.decisions(rows, "controller", 5500000))
        inputs = run.call_args.kwargs["input"].splitlines()
        self.assertEqual([line.split()[4] for line in inputs[:2]], ["0", "1"])
        self.assertEqual([line.split()[-4:] for line in inputs],
                         [["600000", "3300000", "1", "1"], ["600000", "-1", "0", "0"],
                          ["600000", "-1", "0", "0"]])

    def test_h264_observations_are_local_optional_numbers(self):
        fields = dict(h264_progress_key_bytes=69321, h264_reported_queue_bytes=9152,
                      h264_input_queue_bytes=4519, h264_progress_age_ms=125,
                      h264_progress_candidate=1, h264_history_key_bytes=69321,
                      h264_qp46_bytes=67151,
                      h264_history_used=1, h264_first_delta_bytes=67048,
                      h264_first_delta_qp=46)
        trace = [sample(0), sample(1, **fields), sample(2)]
        raw = io.BytesIO("".join("VIDEO_SAMPLE " + json.dumps(row) + "\n"
                                 for row in trace).encode())
        rows = list(video.replay(video.parse(raw)))
        self.assertEqual({key: rows[1][key] for key in fields}, fields)
        self.assertFalse(set(fields).intersection(rows[2]))
        self.assertEqual(list(video.replay(rows)), rows)

    def test_optional_packet_timing(self):
        timed = dict(rtp_packets_sent=8, rtp_send_delay_us=140000)
        samples = [sample(0, **timed), sample(1, retry_bytes=1000, **timed),
                   sample(2, rtp_packets_sent=0, rtp_send_delay_us=0),
                   sample(3, rtp_packets_sent=0, rtp_send_delay_us=1),
                   sample(4, rtp_packets_sent=1), sample(5), sample(7, **timed)]
        trace = io.BytesIO("".join("VIDEO_SAMPLE " + json.dumps(r) + "\n"
                                   for r in samples).encode())
        rows = list(video.replay(video.parse(trace)))
        self.assertEqual([r.get("rtp_mean_delay_us") for r in rows],
                         [None, 17500, None, None, None, None, None])
        self.assertEqual(rows[2]["rtp_packets_sent"], 0)
        for i in (0, 3, 4, 5, 6):
            self.assertFalse(set(video.TIMING).intersection(rows[i]))
        self.assertEqual(rows[3]["primary_bps"], 4000000)
        self.assertEqual(list(video.replay(rows)), rows)

    def test_fixed_trace(self):
        trace = [sample(0), sample(1), sample(2, key_frames=1),
                 sample(3, retry_bytes=125000, nack_delta=4),
                 sample(4, retry_bytes=125000, nack_delta=8),
                 sample(5, pair_rtt_ms=350), sample(6, available_bps=300000),
                 sample(7, available_bps=5000000),
                 sample(8, primary_bytes=0, encoded_bytes=0, encoded_frames=0)]
        output = list(video.replay(trace))
        self.assertEqual(output, list(video.replay(trace)))
        self.assertNotIn("primary_bps", output[0])
        self.assertEqual(output[1]["primary_bps"], 4000000)
        self.assertEqual(output[1]["encoded_bps"], 4800000)
        self.assertEqual(output[3]["retry_pct"], "20.000")
        self.assertEqual(output[5]["retry_bps"], 0)
        self.assertNotIn("available_bps", output[5])
        self.assertEqual(output[8]["state"], "idle")
        self.assertNotIn("retry_pct", output[8])
        for row in output[1:]:
            video.validate_limit(row, 5500000)

    def test_boundaries(self):
        missing = sample(2)
        del missing["retry_bytes"]
        trace = [sample(0), sample(1), sample(0), missing, sample(3, route_epoch=2),
                 sample(4, route_epoch=2, encoder_epoch=2, width=1280),
                 sample(8), sample(9), sample(10, streams=2)]
        self.assertEqual([row["state"] for row in video.replay(trace)],
                         ["baseline", "active", "baseline", "baseline",
                          "baseline", "baseline", "active", "baseline"])
        for changes in ({"sender_failures": 1}, {"limit_ok": 0},
                        {"encoder_request_bps": 5501000}):
            with self.assertRaises(ValueError):
                video.validate_limit(sample(1, **changes), 5500000)

    def test_initial_window_and_reset(self):
        def log(row, prefix=""):
            return (prefix + "VIDEO_SAMPLE " + json.dumps(row) + "\n").encode()

        limits = ("VIDEO_LIMIT relay=1 transport=tcp min=0 start=3000000 max=5500000 ok=1\n"
                  "VIDEO_LIMIT relay=1 transport=tcp min=0 start=0 max=3100000 ok=1\n"
                  "VIDEO_LIMIT relay=1 transport=tcp min=0 start=0 max=5500000 ok=1\n")
        row = sample(1, adaptive_epoch=1, hard_bps=8500000, transport="tcp")
        trace = log(row, limits) + log(dict(row, elapsed_ms=2000, initial_bps=3100000))
        trace += log(dict(row, elapsed_ms=3000, adaptive_epoch=2, initial_bps=4200000))
        rows = list(video.parse(io.BytesIO(trace)))
        self.assertEqual(rows[0]["initial_bps"], 3100000)
        with mock.patch.object(video.subprocess, "run") as run:
            run.return_value.stdout = "".join(f'{r["elapsed_ms"]} stable 3000000\n' for r in rows)
            list(video.decisions(rows, "controller", 12000000))
            self.assertEqual([line.split()[2] for line in run.call_args.kwargs["input"].splitlines()],
                             ["3100000", "8500000", "4200000"])
        override = log(dict(row, initial_bps=4300000), limits)
        self.assertEqual(next(video.parse(io.BytesIO(override)))["initial_bps"], 4300000)
        failed = log(row, limits + "VIDEO_LIMIT relay=1 transport=tcp min=0 start=0 max=1 ok=0\n")
        self.assertNotIn("initial_bps", next(video.parse(io.BytesIO(failed))))
        with self.assertRaises(ValueError):
            list(video.parse(io.BytesIO(log(dict(row, initial_bps=0)))))

    def test_observe_isolation(self):
        observed = sample(1, adaptive_mode="observe", adaptive_write=0, proposed_bps=3200000,
                          hard_bps=8000000, applied_bps=5500000, applied_ok=1)
        video.validate_mode(sample(1), "off")
        video.validate_mode(observed, "observe")
        for field in (dict(adaptive_write=1), dict(applied_bps=3200000),
                      dict(sender_failures=1), dict(adaptive_mode="fixed")):
            with self.assertRaises(ValueError):
                video.validate_mode(dict(observed, **field), "observe")
        with self.assertRaises(ValueError):
            video.validate_mode(observed, "off")
        with self.assertRaises(ValueError):
            video.check_decision(dict(observed, replay_reason="stable", replay_bps=3200000))

    def test_recovery_windows(self):
        rows = [sample(i, applied_bps=5500000, hard_bps=8500000, adaptive_write=1,
                       applied_ok=1, painted_frames=20, feedback_sequence=i, visible=1,
                       feedback_ms=1000, available_bps=5500000) for i in range(18)]
        def analyze_run():
            return analyze(list(video.replay(rows)), 6000, 9000)
        self.assertEqual(analyze_run()["status"], "no_drop")
        for row in rows[6:11]:
            row.update(applied_bps=2000000, hard_bps=2000000, device_reason="low-rate",
                       available_bps=2000000, primary_bytes=10000)
        rows[11].update(adapt_reason="raise", applied_bps=3500000)
        result = analyze_run()
        self.assertEqual(result["target_bps"], 5500000)
        self.assertEqual(result["first_raise_ms"], 2000)
        self.assertEqual(result["target_ms"], 3000)
        self.assertEqual(result["paint_85_ms"], 5000)
        self.assertEqual(result["primary_85_ms"], 6000)
        self.assertEqual(result["post_target_primary_bps"], 4000000)
        rows[-1]["applied_bps"] = 2000000
        self.assertEqual(analyze_run()["status"], "not_recovered")
        for row in rows[9:]:
            row["feedback_sequence"] = 9
        self.assertIsNone(analyze_run()["paint_85_ms"])
        rows[-1]["route_epoch"] = 2
        with self.assertRaises(ValueError):
            analyze_run()

    def test_late_cut_and_post_target_delivery(self):
        rows = [sample(i, adaptive_write=1, applied_ok=1, hard_bps=8000000,
                       applied_bps=5500000) for i in range(24)]

        def run():
            return analyze(list(video.replay(rows)), 6000, 9000)

        for r in rows[10:12]:
            r.update(applied_bps=3300000)
        rows[10]["adapt_reason"] = "severe"
        rows[12]["adapt_reason"] = "raise"
        for r in rows[13:18]:
            r["primary_bytes"] = 100000
        result = run()
        self.assertEqual(result["status"], "recovered")
        self.assertEqual(result["first_cut_after_restore_ms"], 1000)
        self.assertEqual(result["after_low_bps"], 3300000)
        self.assertEqual(result["first_raise_ms"], 3000)
        self.assertEqual(result["target_ms"], 3000)
        self.assertEqual(result["post_target_primary_bps"], 800000)
        del rows[15]["primary_bytes"]
        self.assertIsNone(run()["post_target_primary_bps"])
        rows[-1].update(applied_bps=3300000, adapt_reason="congested")
        self.assertEqual(run()["status"], "not_recovered")
        self.assertIsNone(run()["target_ms"])

    def test_motion_gaps_and_partial_intervals(self):
        rows = [sample(i, adaptive_write=1, applied_ok=1, hard_bps=8000000,
                       applied_bps=5500000, encoder_moving=1, adapt_reason="stable")
                for i in range(20)]
        rows[12].update(encoder_moving=0, adapt_reason="idle")
        del rows[15]["encoder_moving"]
        del rows[18]["primary_bytes"]

        def run():
            return analyze(list(video.replay(rows)), 6000, 8750)["post_restore_motion"]

        self.assertEqual(run(), dict(samples=11, idle=1,
                                     encoder=dict(known=9, moving=8, longest_ms=2250),
                                     capture=dict(known=0, moving=None, longest_ms=None)))
        del rows[12]["adapt_reason"]
        self.assertIsNone(run()["idle"])
        for row in rows:
            row["capture_moving"] = 0
        self.assertEqual(run()["capture"], dict(known=10, moving=0, longest_ms=0))

    def test_fixed_policy_wrapper_counts(self):
        def activity(rows):
            replayed = list(video.replay(rows))
            for row in replayed:
                video.validate_mode(row, "off")
            return encoder_activity(replayed)

        def point(t, n, **kw):
            return sample(t, encoder_inputs=n * 4, encoder_changes=n * 2,
                          extrapolated_frames=n * 7, **kw)

        self.assertIsNone(activity([sample(1), sample(2), point(3, 1)]))
        for key in ("encoder_epoch", "route_epoch", "streams"):
            with self.subTest(key=key):
                self.assertIsNone(activity([point(1, 1), point(2, 2, **{key: 2})]))
        self.assertEqual(activity([point(1, 9), point(2, 1), point(3, 2)]),
                         dict(intervals=1, encoder_inputs=4, encoder_changes=2,
                              extrapolated_frames=7))

    def test_motion_counts_exclude_crossing_and_reset(self):
        rows = [sample(i, adaptive_write=1, applied_ok=1, hard_bps=8000000,
                       applied_bps=5500000) for i in range(16)]

        def run():
            return analyze(list(video.replay(rows)), 6000, 8500)["post_restore_encoder"]

        self.assertIsNone(run())
        for i, row in enumerate(rows):
            row.update(encoder_inputs=i * 4, encoder_changes=i * 2, extrapolated_frames=i * 30)
        self.assertEqual(run(), dict(intervals=6, encoder_inputs=24, encoder_changes=12,
                                     extrapolated_frames=180))
        rows[10]["encoder_epoch"] = 2
        del rows[13]["encoder_inputs"]
        rows[15]["extrapolated_frames"] = 1
        self.assertEqual(run(), dict(intervals=1, encoder_inputs=4, encoder_changes=2,
                                     extrapolated_frames=30))

    def test_cut_above_target(self):
        rows = [sample(i, adaptive_write=1, applied_ok=1, hard_bps=12000000,
                       applied_bps=11062462 if i < 6 else 8296846) for i in range(16)]
        rows[6]["adapt_reason"] = "congested"
        result = analyze(list(video.replay(rows)), 6000, 9000)
        self.assertEqual(result["status"], "stayed_at_or_above_target")
        self.assertEqual(result["target_bps"], 5500000)
        self.assertIsNone(result["target_ms"])
        self.assertIsNone(result["first_raise_ms"])

    def test_recovery_comparison(self):
        rows = []
        for i in range(18):
            cap = 3300000 if 6 <= i < 11 else 5500000
            rows.append(sample(i, adaptive_write=1, applied_ok=1, applied_bps=cap,
                               hard_bps=8000000, encoder_moving=1, capture_moving=1,
                               proposed_bps=cap, adapt_reason="raise" if i == 11 else "hold"))

        def controller(stream, binary, hard):
            self.assertEqual(len(stream), len(rows))
            for r in stream:
                self.assertEqual(r["encoder_moving"], 1)
                seconds = r["elapsed_ms"] // 1000
                at = 11 if r["capture_moving"] else 15
                yield dict(r, replay_reason="raise" if seconds == at else "hold",
                           replay_bps=3300000 if 6 <= seconds < at else 5500000)

        def run():
            return analyze(list(video.replay(rows)), 6000, 9000, "controller")

        with mock.patch("video_recovery.decisions", controller):
            result = run()
            masked = result["open_loop_without_capture"]
            self.assertEqual(result["target_ms"], 2000)
            self.assertEqual(masked["first_raise_ms"], 6000)
            self.assertEqual(masked["target_ms"], 6000)
            self.assertFalse(masked["changed_before_restore"])
            self.assertNotIn("primary_85_ms", masked)
            self.assertIsNone(result["paint_85_ms"])
            self.assertIsNone(result["bandwidth_ms"])
            rows[3]["proposed_bps"] = 1000000
            with self.assertRaisesRegex(ValueError, "decision mismatch"):
                run()
            del rows[3]["capture_moving"]
            with self.assertRaisesRegex(ValueError, "separate motion"):
                run()

    def test_recovery_temporary_ceiling_and_relapse(self):
        rows = [sample(i, adaptive_write=1, applied_ok=1, hard_bps=8000000,
                       applied_bps=4800000) for i in range(20)]

        def run():
            return analyze(list(video.replay(rows)), 6000, 9000)

        for r in rows[6:]:
            r.update(device_reason="low-rate", applied_bps=2000000, hard_bps=2000000)
        self.assertEqual(run()["status"], "not_recovered")
        self.assertEqual(run()["target_bps"], 4800000)
        for i in (12, 15, 16, 17, 18, 19):
            rows[i].update(applied_bps=4800000, hard_bps=8000000, device_reason="idle")
        self.assertEqual(run()["target_ms"], 6000)
        self.assertIsNone(run()["first_raise_ms"])
        rows[14]["adaptive_mode"] = "fixed"
        with self.assertRaisesRegex(ValueError, "dynamic limit"):
            run()
        del rows[14]["adaptive_mode"]
        del rows[11:15]
        with self.assertRaisesRegex(ValueError, "gap"):
            run()

    def test_sources(self):
        data = sample(1, elapsed_ms="1000", token="private",
                      device_reason="paint", painted_frames=15, visible=1)
        line = json.dumps(data).encode() + b"\n"
        log = io.BytesIO(b"DIAG {}\n123.0 VIDEO_SAMPLE " + line)
        rows = list(video.parse(log))
        self.assertNotIn("private", str(rows))
        self.assertEqual(rows[0]["device_reason"], "paint")
        self.assertEqual(rows[0]["painted_frames"], 15)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "test.zip"
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr("video_samples.jsonl", line)
            self.assertEqual(rows, list(video.records(path)))
        for invalid in (sample(1, schema=2), sample(1, elapsed_ms=-1),
                        sample(1, device_reason="private"), sample(1, visible="ip"),
                        sample(1, encoder_path="private")):
            with self.assertRaises(ValueError):
                list(video.parse([json.dumps(invalid).encode()]))


if __name__ == "__main__":
    unittest.main()
