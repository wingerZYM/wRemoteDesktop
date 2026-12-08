"""Exercise signaling capacity alerts using per-run private log and state files."""
from contextlib import redirect_stderr, redirect_stdout
from datetime import datetime
from io import BytesIO, StringIO
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from signaling_capacity import backwards, collect

JOURNAL_DRILL = "--journal-drill" in sys.argv


class CapacityTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.log = Path(temp.name) / "signaling.log"
        self.state = Path(temp.name) / "alerts.json"
        self.base = datetime(2026, 12, 31, 23, 58).timestamp()
        self.unit = ("epoch1", self.base - 1000)
        self.fields = dict(rooms=0, max_rooms=6, workers=0, max_workers=32,
                           denied_403=0, limited_429=100, capacity_503=10, dropped_workers=4)

    def append(self, seconds, text, newline=True):
        stamp = datetime.fromtimestamp(self.base + seconds).strftime("%m%d/%H%M%S.%f")
        with self.log.open("a") as f:
            f.write(f"[{stamp}:INFO:../../signaling.cc:632] {text}" + ("\n" if newline else ""))

    def snapshot(self, seconds, **updates):
        self.fields.update(updates)
        self.append(seconds, "SIGNALING_STATS " + " ".join(f"{k}={v}" for k, v in self.fields.items()))

    def poll(self, seconds):
        with redirect_stderr(StringIO()) as err, redirect_stdout(StringIO()) as out:
            rc = collect(self.log, self.state, instance=lambda: self.unit, now=self.base + seconds)
        self.assertIn(rc, (0, 3))
        if JOURNAL_DRILL:
            sys.stderr.write(err.getvalue())
        events = []
        for line in err.getvalue().splitlines():
            event = json.loads(line[3:])
            self.assertEqual(line[:3], {"critical": "<2>", "ok": "<6>", "warning": "<4>"}[event["status"]])
            events.append((event["component"], event["event"], event["status"]))
        self.last = json.loads(out.getvalue().splitlines()[-1])["checks"]
        return events

    def test_capacity(self):
        self.snapshot(0, rooms=4, workers=25)
        self.assertEqual(self.poll(1), [])
        self.assertEqual(self.last["capacity_503"]["status"], "unknown")
        self.snapshot(60, rooms=5, workers=26, limited_429=119, capacity_503=11)
        self.assertEqual(self.poll(61), [("capacity_503", "alert", "critical")])
        self.assertEqual(self.last["limited_429"]["delta"], 19)
        self.assertEqual(self.poll(65), [])
        self.assertNotIn("rooms", self.last)
        self.log.rename(self.log.with_name("signaling.log-2026-12-31"))
        self.log.touch()
        self.assertEqual(self.poll(70), [])
        self.snapshot(120, limited_429=139, capacity_503=12, dropped_workers=5)
        self.assertCountEqual(self.poll(121), [
            ("rooms", "alert", "warning"), ("workers", "alert", "warning"),
            ("limited_429", "alert", "warning"), ("dropped_workers", "alert", "critical")])
        self.snapshot(180, limited_429=160, capacity_503=13, dropped_workers=6)
        self.assertEqual(self.poll(181), [])
        self.snapshot(240, rooms=0, workers=0)
        self.assertCountEqual(self.poll(241), [(k, "recovered", "ok") for k in
                              ("rooms", "workers", "limited_429", "capacity_503", "dropped_workers")])
        self.assertEqual(self.poll(245), [])

    def test_restart_and_staleness(self):
        self.snapshot(0)
        self.poll(1)
        self.unit = None
        self.assertEqual(self.poll(6), [("snapshot", "alert", "critical")])
        self.unit = ("epoch2", self.base + 10)
        self.append(10, "SIGNALING_STARTED version=1.3.1 port=45875")
        self.assertEqual(self.poll(30), [])
        self.assertEqual(self.last["snapshot"]["status"], "unknown")
        self.snapshot(71, limited_429=0, capacity_503=1, dropped_workers=0)
        self.assertCountEqual(self.poll(72), [("snapshot", "recovered", "ok"),
                                               ("capacity_503", "alert", "critical")])
        self.assertEqual(self.last["capacity_503"]["delta"], 1)
        self.assertEqual(self.poll(252), [("snapshot", "alert", "critical")])
        self.assertEqual(self.poll(300), [])
        self.snapshot(310)
        self.assertCountEqual(self.poll(311), [("snapshot", "recovered", "ok"),
                                                ("capacity_503", "recovered", "ok")])

    def test_partial_malformed_and_regression(self):
        self.snapshot(0)
        self.poll(1)
        self.append(60, "SIGNALING_STATS rooms=5", newline=False)
        self.assertEqual(self.poll(62), [])
        with self.log.open("a") as f:
            f.write("\n")
        self.assertEqual(self.poll(65), [("snapshot", "alert", "critical")])
        self.snapshot(120, limited_429=0, capacity_503=0, dropped_workers=0)
        self.assertEqual(self.poll(121), [("snapshot", "recovered", "ok")])
        self.assertEqual(self.last["limited_429"]["status"], "unknown")
        self.snapshot(180, limited_429=20)
        self.assertEqual(self.poll(181), [("limited_429", "alert", "warning")])

    def test_missed_tick(self):
        self.snapshot(0)
        self.poll(1)
        self.snapshot(60, rooms=5, capacity_503=11)
        self.snapshot(120, rooms=5)
        self.assertCountEqual(self.poll(125), [("rooms", "alert", "warning"),
            ("capacity_503", "alert", "critical"), ("capacity_503", "recovered", "ok")])
        self.snapshot(240, limited_429=139)
        self.assertEqual(self.poll(241), [])
        self.assertEqual(self.last["limited_429"]["interval_s"], 120)

    def test_403_checkpoint_upgrade_and_minute_threshold(self):
        self.snapshot(0, denied_403=150)
        self.poll(1)
        old = json.loads(self.state.read_text())
        del old["checkpoint"]["counts"]["denied_403"]
        self.state.write_text(json.dumps(old))
        self.snapshot(60, denied_403=250, dropped_workers=5)
        self.assertEqual(self.poll(61), [("dropped_workers", "alert", "critical")])
        self.assertEqual(self.last["denied_403"], {"status": "unknown"})
        self.snapshot(120, denied_403=269)
        self.poll(121)
        self.assertEqual(self.last["denied_403"]["delta"], 19)
        self.snapshot(240, denied_403=309)
        self.assertEqual(self.poll(241), [("denied_403", "alert", "warning")])
        self.snapshot(300, denied_403=329)
        self.assertEqual(self.poll(301), [])
        self.snapshot(360)
        self.assertEqual(self.poll(361), [("denied_403", "recovered", "ok")])

    def test_old_snapshot_without_403_keeps_other_counters(self):
        del self.fields["denied_403"]
        self.snapshot(0)
        self.poll(1)
        self.snapshot(60, dropped_workers=5)
        self.assertEqual(self.poll(61), [("dropped_workers", "alert", "critical")])
        self.assertEqual(self.last["denied_403"], {"status": "unknown"})

    def test_reverse_reader(self):
        large = b"x" * 65539
        self.assertEqual(list(backwards(BytesIO(large + b"\nabc\npartial"))), [b"abc", large])
        self.assertEqual(list(backwards(BytesIO(large))), [])


if __name__ == "__main__":
    if JOURNAL_DRILL:
        unittest.main(argv=[sys.argv[0], "CapacityTest.test_capacity"])
    else:
        unittest.main()
