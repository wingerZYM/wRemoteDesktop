import unittest

from session_report import distribution, summary


class SessionReportTest(unittest.TestCase):
    def test_counts_and_order(self):
        events = [dict(event="start", rounds=1, messages=6, directions=2),
                  dict(event="passed", round=1, host_index=0, messages=6),
                  dict(event="passed", round=1, host_index=1, messages=6),
                  dict(event="complete")]
        self.assertTrue(summary(events)["complete"])
        self.assertEqual(summary(events)["receipts"], 12)
        self.assertFalse(summary(events[:-1])["complete"])
        self.assertFalse(summary([*events[:2], events[1], events[3]])["complete"])
        self.assertFalse(summary([*events[:3], dict(event="failed"), events[3]])["complete"])
        events[2]["messages"] -= 1
        self.assertFalse(summary(events)["complete"])

    def test_no_percentile_for_small_samples(self):
        self.assertNotIn("p95", distribution(range(19)))
        self.assertEqual(distribution(range(1, 21))["p95"], 19)

    def test_abba(self):
        modes = ["default", "on", "on", "default"]
        events = [dict(event="start", rounds=1, modes=modes, interrupt=False)]
        for i, mode in enumerate(modes):
            events.append(dict(event="passed", tag=f"001-{i+1:02}-{mode}",
                               mode=mode, median_motion_fps=14+i))
        events.append(dict(event="complete"))
        self.assertTrue(summary(events)["complete"])
        self.assertEqual(summary(events)["paint_fps"]["on"]["median"], 15.5)
        events[2], events[3] = events[3], events[2]
        self.assertFalse(summary(events)["complete"])


if __name__ == "__main__":
    unittest.main()
