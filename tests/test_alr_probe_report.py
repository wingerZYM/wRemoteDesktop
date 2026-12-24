"""Check interval trace integrity and accounting, without emulating WebRTC."""
import unittest

import alr_probe_report as report


class ProbeReportTests(unittest.TestCase):
    def setUp(self):
        self.host = [
            ["probe", 10, "arm", 1],
            ["probe", 15, "period", 5000],
            ["probe", 20, "alr", 1],
            ["probe", 30, "periodic", 1, 1, 500000, -1],
            ["probe", 50, "cluster", 2, 1000000, 15, 5, 1, 2],
            ["probe", 51, "periodic", 1, 2, 500000, 2],
            ["probe", 80, "sent", 2, 1000, 0],
            ["probe", 90, "sent", 2, 800, 1],
            ["probe", 100, "sent", -1, 300, 1],
            ["probe", 101, "feedback", 2, -1],
            ["probe", 102, "feedback", 2, 912000],
            ["probe", 103, "bwe", 1, 800000, 912000, 1, 912000, 2, 500000],
            ["probe", 25100, "alr", 0],
        ]

    def test_feedback_across_boundary(self):
        events = report.probe_trace(self.host, 0, 5)
        before = report.signals(events, 25, 100)
        after = report.signals(events, 100, 50100)
        self.assertEqual(before["alr_cluster_ids"], [2])
        self.assertEqual(sum(before["due_checks"].values()), 2)
        self.assertEqual(before["probes"][0]["last_valid_bps"], 912000)
        self.assertEqual(before["used_feedback"], 0)
        self.assertIsNone(before["first_used_ms"])
        self.assertEqual(after["used_feedback"], 1)
        self.assertEqual(after["first_used_ms"], 0)
        self.assertEqual(after["clusters"], 0)
        self.assertEqual(before["padding_bytes"], 800)
        self.assertEqual(before["probe_padding_bytes"], 800)
        self.assertEqual(after["probe_padding_bytes"], 0)
        self.assertEqual(after["padding_bytes"], 300)
        self.assertEqual(after["other_padding_bytes"], 300)
        self.assertEqual(after["padding_bps"], 48000)
        self.assertEqual(after["alr_ms"], 25)

    def test_no_cluster_when_checks_blocked(self):
        events = report.probe_trace(self.host, 5, 5)
        part = report.signals(events, 20, 30)
        self.assertEqual(part["due_checks"], {"loss_limited": 1})
        self.assertEqual(part["alr_cluster_ids"], [])

    def test_wrong_or_incomplete_arm(self):
        with self.assertRaises(ValueError):
            report.probe_trace(self.host, 0, 30)
        for extra in (["probe-error"], ["probe", 6, "period", 30000],
                      ["probe", 7, "unknown"], ["probe", 8, "sent", 1],
                      ["probe", 51, "periodic", 1, 2, 500000, 99],
                      ["probe", 52, "sent", -1, -400, 1], self.host[4]):
            with self.subTest(extra=extra), self.assertRaises(ValueError):
                report.probe_trace(self.host + [extra], 0, 5)

    def test_reject_mixed_arms_and_missing_times(self):
        mixed = self.host + [["probe", 500, "arm", 0]]
        with self.assertRaises(ValueError):
            report.probe_trace(mixed, 0, 5)
        with self.assertRaises(ValueError):
            report.sample_origin([["event", 1000, "VIDEO_SAMPLE {}"]], [])
        with self.assertRaises(ValueError):
            report.sample_origin([["event", 1000, "VIDEO_SAMPLE {}"],
                                  ["event", 1010000, "VIDEO_SAMPLE {}"]],
                                 [{"elapsed_ms": 1}, {"elapsed_ms": 1001}])

    def test_sender_only_still_requires_both_routes_and_4k(self):
        ice = dict(host=["relay", "relay", "tcp"], viewer=["relay", "relay", "tcp"])
        for routes, width in ((ice, 896), ({"host": ice["host"]}, 3840)):
            with self.subTest(routes=routes, width=width), self.assertRaisesRegex(
                    ValueError, "4K TURN"):
                report.fixed([dict(width=width, height=2160)], {},
                             dict(mode="default", ice=routes), sender_only=True)

    def test_limit_writes_between_samples(self):
        events = ["VIDEO_LIMIT relay=0 transport= min=0 start=0 max=100000000 ok=1",
                  "VIDEO_LIMIT relay=1 transport=tcp min=0 start=3000000 max=5500000 ok=1",
                  "VIDEO_SENDER_LIMIT max=5500000 ok=1"]
        report.verify_relay_limits(events)
        for extra in (events[:2], events + [events[0]],
                      events + ["VIDEO_SENDER_LIMIT max=4125000 ok=1", events[-1]]):
            with self.assertRaises(ValueError):
                report.verify_relay_limits(extra)


if __name__ == "__main__":
    unittest.main()
