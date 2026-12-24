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


if __name__ == "__main__":
    unittest.main()
