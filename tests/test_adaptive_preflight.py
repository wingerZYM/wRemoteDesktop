"""Negative controls for the strict, same-package relay audit."""
import unittest
from unittest.mock import patch

import adaptive_preflight as audit


def events(mode):
    return [
        dict(event="start", rounds=1, modes=[mode], binaries=["sha", "sha"],
             versions=dict(host="2.3.9", viewer="2.3.9"), transport="tcp",
             interrupt=False, prefer_codec="h264", limit_kbps=12000, receive_mbps=None,
             override_receive_mbps=None, expect_ignored_limit=False, h264_only=False,
             legacy_signaling_version=None),
        dict(event="passed", tag="001-01-" + mode, mode=mode, route="tcp",
             ice={side: ["relay", "relay", "tcp"] for side in ("host", "viewer")},
             samples=3, frames=20, paint_samples=3, epoch=1, codec="H264", backend="OpenH264",
             encoder_path=None, first_limit=audit.FIXED, median_motion_fps=10,
             cuts=0, raises=0, feedback_sequences=0, capture_samples=0),
        dict(event="complete")]


def samples(mode):
    out = []
    for tick in range(3):
        row = dict(elapsed_ms=1000 * (tick + 1), route_epoch=1, encoder_epoch=1, streams=1,
                   route="relay", transport="tcp", encoder_codec="H264", encoder_backend="OpenH264",
                   width=1280, height=720, limit_bps=audit.FIXED, sender_limit_bps=audit.FIXED,
                   start_bps=0, limit_ok=1, sender_ok=1, sender_count=1, sender_failures=0,
                   encoder_request_bps=2000000, pair_rtt_ms=10, available_bps=3000000)
        if tick:
            row.update(sample_ms=1000, encoded_frames=10, key_frames=0, encoded_bytes=250000,
                       primary_bytes=250000, retry_bytes=0, nack_delta=0, pli_delta=0,
                       rtp_packets_sent=210, rtp_send_delay_us=30000)
        if mode in ("observe", "on"):
            row.update(adaptive_mode=mode, adaptive_epoch=1, adaptive_write=int(mode == "on"),
                       proposed_bps=audit.FIXED, hard_bps=audit.HARD, applied_bps=audit.FIXED,
                       applied_ok=1, initial_bps=audit.FIXED, encoder_moving=1, capture_moving=0,
                       adapt_reason="hold")
        out.append(row)
    return out


class SessionTest(unittest.TestCase):
    def test_require_both_hashes_ice_and_isolated_flags(self):
        audit.check_session(events("default"), "default", "sha")
        for change in ({"binaries": ["sha", "other"]}, {"h264_only": True},
                       {"receive_mbps": 2}, {"modes": ["off"]}):
            data = events("default")
            data[0].update(change)
            with self.assertRaises(ValueError):
                audit.check_session(data, "default", "sha")
        data = events("default")
        data[1]["ice"].pop("viewer")
        with self.assertRaises(ValueError):
            audit.check_session(data, "default", "sha")
        with self.assertRaises(ValueError):
            audit.check_session(events("default")[:-1], "default", "sha")

    def test_bad_sample_cannot_vanish_in_replay(self):
        report = events("off")[1]
        audit.check_samples(samples("off"), report, None)
        for change in (dict(elapsed_ms=1000), dict(sample_ms=1200), dict(encoder_epoch=2),
                       dict(route_epoch=2), dict(sender_ok=0), dict(adaptive_write=0),
                       dict(encoder_backend="hardware"), dict(width=640), dict(feedback_sequence=1)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                rows = samples("off")
                rows[1].update(change)
                audit.check_samples(rows, report, None)
        for key in ("retry_bytes", "rtp_send_delay_us", "available_bps", "pair_rtt_ms"):
            rows = samples("off")
            del rows[2][key]
            with self.assertRaises(ValueError):
                audit.check_samples(rows, report, None)

    @patch("adaptive_preflight.video.decisions")
    def test_proposal_is_not_a_write(self, decisions):
        decisions.side_effect = lambda rows, *_: [
            dict(row, replay_bps=row["proposed_bps"], replay_reason=row["adapt_reason"])
            for row in rows]
        rows, report = samples("observe"), events("observe")[1]
        rows[-1].update(proposed_bps=3300000, adapt_reason="severe")
        report.update(cuts=1)
        audit.check_samples(rows, report, None)
        rows[-1].update(adaptive_write=1)
        with self.assertRaises(ValueError):
            audit.check_samples(rows, report, None)
        rows, report = samples("on"), events("on")[1]
        rows[-1].update(proposed_bps=3300000, adapt_reason="severe")
        report.update(cuts=1)
        with self.assertRaises(ValueError):
            audit.check_samples(rows, report, None)
        rows[-1].update(applied_bps=3300000, sender_limit_bps=3300000, limit_bps=3300000)
        audit.check_samples(rows, report, None)
        rows[-1]["adaptive_epoch"] = 2
        with self.assertRaises(ValueError):
            audit.check_samples(rows, report, None)


class ScreenTest(unittest.TestCase):
    def setUp(self):
        self.source = [(i + 1, i * 40000) for i in range(26)]
        self.viewer = [(1, i * 50000) for i in range(20)]
        rates = [20000, 7200, 3000, 10000, 20000]
        self.timeline = dict(
            limits=[[i * 45000000, rate] for i, rate in enumerate(rates)],
            end_us=225000000, source=[(1, 0), (2, 140000000)],
            viewer=[(1, t) for t in range(89950000, 135050000, 50000)])

    def test_freezes_keep_aging_and_end_is_exclusive(self):
        score = audit.frame_age(self.source, self.viewer + [(26, 1000000)], 0, 1000000)
        self.assertEqual(score, dict(screen_samples=20, age_p95_ms=900))

    def test_missing_invalid_future_and_reversed(self):
        for bad in (self.viewer[2:], self.viewer[:-2], self.viewer[:5] + self.viewer[6:],
                    self.viewer[:3] + [(2, 150000)] + self.viewer[4:],
                    [(2, 0)] + self.viewer[1:], [(None, 0)] + self.viewer[1:],
                    [(27, 0)] + self.viewer[1:], self.viewer[::-1]):
            with self.assertRaises(ValueError):
                audit.frame_age(self.source, bad, 0, 1000000)
        with self.assertRaises(ValueError):
            audit.frame_age(self.source + [self.source[-1]], self.viewer, 0, 1000000)

    def test_five_stages_and_trace_coverage(self):
        timeline = self.timeline
        rows = [dict(elapsed_ms=1000), dict(elapsed_ms=225000)]
        self.assertEqual(audit.measure(rows, "default", timeline)["screen_samples"], 900)
        for change in (dict(end_us=224999999), dict(limits=timeline["limits"][1:]),
                       dict(source=[(1, 0)]), dict(viewer=timeline["viewer"][1:])):
            with self.assertRaises(ValueError):
                audit.measure(rows, "default", dict(timeline, **change))

    def test_no_cut_is_not_a_recovery(self):
        timeline = self.timeline
        rows = samples("on")
        rows.extend(dict(rows[-1], elapsed_ms=t * 1000) for t in range(4, 226))
        replayed = list(audit.video.replay(rows))
        result = audit.measure(replayed, "on", timeline)
        self.assertEqual(result["cuts_in_stage"], 0)
        self.assertEqual(result["recovery"]["status"], "no_drop")
        self.assertIsNone(result["recovery"]["target_ms"])
        for row in replayed[89:]:
            row.update(applied_bps=3300000)
        replayed[89]["adapt_reason"] = "severe"
        result = audit.measure(replayed, "on", timeline)
        self.assertEqual(result["cuts_in_stage"], 1)
        self.assertEqual(result["recovery"]["status"], "not_recovered")


class CrossMachineTest(unittest.TestCase):
    def setUp(self):
        # Viewer is ahead by 4 seconds and runs 100 ppm fast.
        def local(t):
            return 4000000 + t + round(t / 10000)
        self.rows = [dict(elapsed_ms=1000 * i, primary_bytes=1234,
                          encoded_frames=20, encoder_request_bps=2000000) for i in range(1, 226)]
        self.timeline = dict(
            limits=[[i * 45000000, rate] for i, rate in enumerate([20000, 7200, 3000, 10000, 20000])],
            end_us=225000000,
            clock=[[t - 200, local(t), local(t), t + 200] for t in (0, 90000000, 225000000)],
            source=[[i + 1, i * 50000] for i in range(4500)],
            viewer=[[i + 1, local(i * 50000 + 20000)] for i in range(4500)])

    def measure(self, **changes):
        return audit.measure(self.rows, "default", dict(self.timeline, **changes), (300, 110))

    def test_offsets_drift_pairing_and_freezes(self):
        report = self.measure()
        self.assertEqual(report["age_p95_ms"], 20)
        self.assertEqual(report["calibration"]["host_minus_viewer_us"], [-4000000, -4009000, -4022500])
        self.assertEqual([s["screen_samples"] for s in report["stages"]], [900] * 5)
        self.assertEqual(report["calibration"]["error_us"], 200)
        self.assertAlmostEqual(report["calibration"]["drift_ppm"][0], -99.990001)
        frozen = [[1, t] for _, t in self.timeline["viewer"]]
        report = self.measure(viewer=frozen)
        self.assertEqual(report["stages"][-1]["distinct_new_frames"], 0)
        self.assertGreater(report["age_p95_ms"], 130000)

    def test_no_extrapolation_bad_probe_or_excessive_drift(self):
        a, b, c = self.timeline["clock"]
        for probes in ([b, c], [a, b], [a, a, c], [a, c, b], [a, [0, 5, 4, 6], c],
                       [a, [b[0], b[1], b[2], b[3] + 1000], c],
                       [a, [b[0], b[1] + 5000, b[2] + 5000, b[3]], c]):
            with self.subTest(probes=probes), self.assertRaises(ValueError):
                self.measure(clock=probes)

    def test_missing_source_and_each_stage_including_boundaries(self):
        for field, indices in (("source", [1, 4400]), ("viewer", [5, 899, 900, 1720, 2500, 3100, 4210])):
            original = self.timeline[field]
            for i in indices:
                with self.subTest(field=field, i=i), self.assertRaises(ValueError):
                    self.measure(**{field: original[:i] + original[i + 1:]})
        self.rows = self.rows[:-9]
        with self.assertRaises(ValueError):
            self.measure()

    def test_separate_hashes_are_ordered(self):
        data = events("default")
        data[0].update(binaries=["host", "viewer"])
        audit.check_session(data, "default", ("host", "viewer"))
        with self.assertRaises(ValueError):
            audit.check_session(data, "default", ("viewer", "host"))

    def test_require_two_real_cuts_and_recovery(self):
        sessions = [dict(mode=m, stages=[dict(distinct_new_frames=10)] * 5, cuts_in_stage=1,
                         recovery=dict(status="recovered", primary_85_ms=5200)) for m in audit.V1]
        self.assertEqual(audit.v1_status(sessions), "ready_for_v2")
        sessions[3].update(cuts_in_stage=0)
        self.assertEqual(audit.v1_status(sessions), "insufficient_drop")
        sessions[4]["recovery"].update(primary_85_ms=None)
        self.assertEqual(audit.v1_status(sessions), "primary_not_recovered")
        sessions[4]["recovery"].update(status="not_recovered")
        self.assertEqual(audit.v1_status(sessions), "not_recovered")
        sessions[2]["stages"][-1].update(distinct_new_frames=0)
        self.assertEqual(audit.v1_status(sessions), "playback_not_recovered")


if __name__ == "__main__":
    unittest.main()
