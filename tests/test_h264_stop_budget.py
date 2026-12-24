import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from h264_stop_budget import (estimate, first_qp51, refinement_usage, scenarios,
                              send_window, text_quality)


LOG = """STOP_BEGIN late=1 quarters=2 tail=1
STOP late=1 ms=3200 skipped tail=0
STOP late=1 ms=0 key=1 qp=51 bytes=10000 text=0.75000 tail=0 ready_us=10000
STOP late=1 ms=5000 key=1 qp=51 bytes=200000 text=0.70000 tail=0 ready_us=5100000
STOP late=1 ms=7100 key=0 qp=44 bytes=45000 text=0.90000 tail=0 ready_us=7110000
STOP late=1 ms=8200 key=0 qp=42 bytes=10000 text=0.95000 tail=1 ready_us=8210000
STOP_END frames=4
"""


def stop_with_early_delta():
    delta = "STOP late=1 ms=4850 key=0 qp=45 bytes=50000 text=0.89000 tail=0 ready_us=4850000"
    log = LOG.replace("STOP late=1 ms=5000", delta + "\nSTOP late=1 ms=5000")
    run, = scenarios(log.replace("frames=4", "frames=5").splitlines())
    return run


def ordinary_stop():
    log = [line.replace("late=1", "late=0").replace("frames=4", "frames=3")
           for line in LOG.splitlines() if "ms=5000" not in line]
    run, = scenarios(log)
    return run


def page_log(page, key=101, delta=140, qp=45):
    late = int(page >= 5)
    at = 5000 if late else 0
    extra = ("STOP late=1 ms=0 key=1 qp=51 bytes=600 text=0.7 tail=0 ready_us=5000\n"
             if late else "")
    return (f"STOP_BEGIN late={late} quarters=4 tail=0 kbps=354 page={page}\n"
            f"{extra}STOP late={late} ms={at} key=1 qp=51 bytes={key} text=0.7 tail=0 "
            f"ready_us={at * 1000 + 1000}\n"
            f"STOP late={late} ms=6000 key=0 qp={qp} bytes={delta} text=0.9 tail=0 "
            f"ready_us=6010000\nSTOP_END frames={2 + late}\n")


def jitter_log(retry):
    ticks = []
    for ms in (3200, 3750, 4300, 4850, 6000, 6550, 7100, 7650):
        times = [ms + 18 if ms == 6000 else ms]
        if retry and ms >= 6550:
            # Subsequent slots must also clear the new 550 ms boundary.
            times = [ms, ms + 33] if ms == 6550 else [ms + 33]
        for at in times:
            accepted = at != 6550
            ticks.append(f"STOP_TICK ms={ms} at_ms={at} next_frame={int(retry)} "
                         f"scheduled={int(accepted)}")
            if accepted and ms != 6000:
                ticks.append(f"STOP late=0 ms={ms} skipped tail=0")
    ticks = "\n".join(ticks)
    first = page_log(1).replace("ready_us=6010000", "ready_us=6020000")
    return first.replace("STOP late=0 ms=0", ticks + "\nSTOP late=0 ms=0") + "".join(
        page_log(i) for i in range(2, 7))


class StopBudgetTest(unittest.TestCase):
    def setUp(self):
        self.run_data, = scenarios(LOG.splitlines())

    def test_queue_and_exact_deadline(self):
        # At 50,000 bytes/s the second IDR blocks the delta until 9.1 s.
        result = estimate(self.run_data, 400)
        self.assertEqual([r["finish_ms"] for r in result["frames"]], [210, 9100, 10000])
        self.assertEqual(result["last_serialized_text"], 0.9)
        self.assertEqual(result["refinement_bytes"], 45000)
        self.assertEqual(estimate(self.run_data, 400, 1)["last_serialized_text"], 0.7)

    def test_sparse_and_next_capture(self):
        for retry in (False, True):
            first, *rest = scenarios(jitter_log(retry).splitlines())
            info = first["cadence"]
            self.assertEqual(info["next_frame"], retry)
            self.assertEqual(info["attempts"], 8 + retry)
            self.assertEqual(info["scheduled"], 7 + retry)
            self.assertEqual(info["rejected"], 1)
            self.assertEqual(info["recovered"], int(retry))
            self.assertEqual(info["missed"], int(not retry))
            self.assertEqual(info["no_packet"], 6 + retry)
            self.assertEqual([t["early_ms"] for t in info["ticks"] if not t["scheduled"]], [18])
            self.assertNotIn("cadence", rest[0])

    def test_last_capture_can_still_be_one_ms_early(self):
        log = jitter_log(True).replace("at_ms=6018", "at_ms=6067")
        log = log.replace("at_ms=6583 next_frame=1 scheduled=1",
                          "at_ms=6583 next_frame=1 scheduled=0")
        log = log.replace("STOP late=0 ms=6550 skipped tail=0",
                          "STOP_TICK ms=6550 at_ms=6616 next_frame=1 scheduled=0")
        log = log.replace("ready_us=6020000", "ready_us=6068000")
        first, *_ = scenarios(log.splitlines())
        info = first["cadence"]
        self.assertEqual(info["missed"], 1)
        self.assertEqual([t["early_ms"] for t in info["ticks"] if t["ms"] == 6550], [67, 34, 1])

    def test_invalid_attempts(self):
        log = jitter_log(True)
        for bad in (log.replace("at_ms=6583", "at_ms=6567"),
                    log.replace("at_ms=6583", "at_ms=6549"),
                    log.replace("next_frame=1", "next_frame=0"),
                    log.replace("scheduled=0", "scheduled=1"),
                    log.replace("at_ms=7683", "at_ms=8001"),
                    log.replace("ms=7650 skipped", "ms=7100 skipped"),
                    log.replace("STOP_TICK ms=3750", "INVALID ms=3750")):
            with self.subTest(log=bad), self.assertRaises(ValueError):
                list(scenarios(bad.splitlines()))

    def test_qp43_audit_uses_remaining_queue_after_first_delta(self):
        # At 400 kbit/s, the repeat key and 5,000-byte delta finish at 9.2 s.
        first = "STOP late=1 ms=6000 key=0 qp=51 bytes=5000 text=0.72 tail=0 ready_us=6020000"
        log = LOG.replace("STOP late=1 ms=7100", first + "\nSTOP late=1 ms=7100")
        log = log.replace("frames=4", "frames=5").replace("qp=44 bytes=45000", "qp=43 bytes=40000")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "probe.log"
            path.write_text(log)
            tool = Path(__file__).with_name("h264_stop_budget.py")
            command = [sys.executable, "-B", str(tool), str(path), "--kbps", "400", "--qp43-audit"]
            row, = json.loads(subprocess.check_output(command))
        audit = row["frames"][-1].pop("qp43_audit")
        run, = scenarios(log.splitlines())
        self.assertEqual(row, estimate(run, 400))
        self.assertEqual(audit["key_ms"], 5000)
        self.assertEqual(audit["first_bytes"], 5000)
        self.assertEqual(audit["predicted_bytes"], 400000)
        self.assertEqual(audit["queue_ms"], 2090)
        self.assertEqual(audit["text_gain"], 0.18)
        self.assertEqual(audit["available_bytes"], 40000)
        self.assertEqual(audit["shortfall_bytes"], 0)
        self.assertTrue(row["frames"][-1]["on_time"])
        for delay, shortfall in ((1, 50), (801, 40000)):
            result = estimate(run, 400, delay, qp43_audit=True)
            self.assertEqual(result["frames"][-1]["qp43_audit"]["shortfall_bytes"], shortfall)

    def test_qp51_audit_keeps_real_serialization(self):
        first = "STOP late=0 ms=6000 key=0 qp=51 bytes=350 text=0.69 tail=0 ready_us=6020000"
        log = LOG.replace("late=1", "late=0").replace("qp=44", "qp=43")
        log = "\n".join(first if "ms=5000" in line else line for line in log.splitlines())
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "stop.log"
            path.write_text(log)
            command = [sys.executable, "-B", str(Path(__file__).with_name("h264_stop_budget.py")),
                       str(path), "--kbps", "100", "--qp43-audit"]
            plain, = json.loads(subprocess.check_output(command))
            row, = json.loads(subprocess.check_output(command + ["--qp51-audit"]))
        self.assertEqual(row.pop("qp51_audit"), dict(
            first_ms=6000, first_bytes=350, first_on_time=True, text_gain=-0.06,
            next_delta_ms=7100, next_qp=43, next_bytes=45000, next_on_time=False))
        self.assertEqual(row, plain)

    def test_qp51_audit_excludes_repeated_key_and_tail(self):
        key, repeat, delta, tail = estimate(self.run_data, 354, include_tail=True)["frames"]
        first = dict(delta, ms=4300, qp=51)
        for frames in ([key], [key, delta, first], [key, repeat, first],
                       [key, dict(tail, qp=51)], [dict(key, qp=50), first]):
            self.assertIsNone(first_qp51(frames))
        for frames in ([key, first], [key, first, repeat, delta], [key, first, tail]):
            self.assertIsNone(first_qp51(frames)["next_qp"])

    def test_qp43_requires_one_qp51_delta_on_same_key(self):
        run = ordinary_stop()
        key, delta, tail = run["frames"]
        first = dict(delta, qp=51)
        target = dict(delta, qp=43)
        for frames in ([key, target], [key, first, key, target],
                       [key, first, first, target], [key, delta, target],
                       [dict(key, qp=50), first, target], [key, first, dict(tail, qp=43)]):
            row = estimate(dict(run, frames=frames), 354, include_tail=True, qp43_audit=True)
            self.assertNotIn("qp43_audit", row["frames"][-1])

    def test_qp46_audit_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "probe.log"
            path.write_text(LOG.replace("qp=44", "qp=46"))
            tool = Path(__file__).with_name("h264_stop_budget.py")
            command = [sys.executable, "-B", str(tool), str(path), "--kbps", "400"]
            plain, = json.loads(subprocess.check_output(command))
            audited, = json.loads(subprocess.check_output(command + ["--qp46-audit"]))
        self.assertNotIn("qp46_audit", plain["frames"][-1])
        self.assertEqual(audited["frames"][-1]["qp46_audit"]["predicted_bytes"], 250000)

    def test_series_cli_matches_only_adjacent_pages_of_the_same_pair(self):
        log = (page_log(1) + page_log(2, key=111) + page_log(3, qp=46) +
               page_log(4) + page_log(5, qp=46) + page_log(6, key=111, qp=46))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "series.log"
            path.write_text(log)
            tool = Path(__file__).with_name("h264_stop_budget.py")
            command = [sys.executable, "-B", str(tool), str(path), "--kbps", "354",
                       "--qp45-audit", "--qp46-audit"]
            runs = json.loads(subprocess.check_output(command))
        self.assertEqual([r["page"] for r in runs], list(range(1, 7)))
        audits = [r["frames"][-1][f"qp{qp}_audit"]
                  for r, qp in zip(runs, (45, 45, 46, 45, 46, 46))]
        self.assertEqual([i + 1 for i, a in enumerate(audits) if "history" in a], [2, 6])
        self.assertEqual(audits[1]["predicted_bytes"], 150)
        self.assertEqual(audits[1]["error_bytes"], 10)
        self.assertEqual(audits[5]["key_ms"], 5000)
        self.assertEqual(audits[5]["predicted_bytes"], 139)
        for audit in (audits[1], audits[5]):
            self.assertEqual(audit["history"]["predicted_bytes"], 154)
            self.assertEqual(audit["history"]["error_bytes"], 14)

    def test_series_rejects_missing_pages_and_wrong_key_roles(self):
        for log in (page_log(1), page_log(2), page_log(1) * 2, page_log(1) + LOG,
                    page_log(1).replace("late=0", "late=1"), page_log(1) + page_log(3)):
            with self.subTest(log=log), self.assertRaises(ValueError):
                list(scenarios(log.splitlines()))

    def test_qp45_audit_keeps_prior_deltas_out_of_history(self):
        pages = list(scenarios("".join(page_log(i) for i in range(1, 7)).splitlines()))
        earlier, current = pages[:2]
        self.assertNotIn("qp45_audit", estimate(current, 354, qp46_audit=True)["frames"][1])
        for change in (dict(qp=46), dict(tail=True), dict(key=True)):
            previous = dict(earlier, frames=[earlier["frames"][0],
                                             dict(earlier["frames"][1], **change),
                                             earlier["frames"][1]])
            result = estimate(current, 354, qp45_audit=True, previous=previous)
            self.assertNotIn("history", result["frames"][-1]["qp45_audit"])
        current["frames"][0]["qp"] = 50
        result = estimate(current, 354, qp45_audit=True, previous=earlier)
        self.assertNotIn("qp45_audit", result["frames"][-1])

    def test_qp46_audit_uses_latest_key_and_actual_queue(self):
        run = stop_with_early_delta()
        for frame in run["frames"]:
            frame["qp"] = 51 if frame["key"] else 46
        result = estimate(run, 400, include_tail=True, qp46_audit=True)
        first, early, repeat, recovery, tail = result["frames"]
        self.assertEqual(early["qp46_audit"]["error_bytes"], -37500)
        self.assertEqual(recovery["qp46_audit"], dict(
            key_ms=5000, key_bytes=200000, predicted_bytes=250000,
            error_bytes=205000, predicted_finish_ms=14850, predicted_on_time=False))
        for frame in (first, repeat, tail):
            self.assertNotIn("qp46_audit", frame)
        baseline = estimate(run, 400, include_tail=True)
        for frame in result["frames"]:
            frame.pop("qp46_audit", None)
        self.assertEqual(result, baseline)

    def test_qp46_audit_rounding_and_reference(self):
        run = ordinary_stop()
        key, delta, tail = run["frames"]
        key.update(qp=51, bytes=36001)
        delta.update(qp=46)
        tail.update(qp=46)
        frames = estimate(run, 400, deadline_ms=8010, include_tail=True,
                          qp46_audit=True)["frames"]
        self.assertTrue(frames[1]["on_time"])
        self.assertEqual(frames[1]["qp46_audit"]["predicted_bytes"], 45002)
        self.assertFalse(frames[1]["qp46_audit"]["predicted_on_time"])
        self.assertNotIn("qp46_audit", frames[2])
        key.update(qp=50)
        tail.update(ms=7600, tail=False)
        for frame in estimate(run, 400, qp46_audit=True)["frames"]:
            self.assertNotIn("qp46_audit", frame)

    def test_measured_origin_is_counted_once_across_both_keys(self):
        def with_origin(ms):
            return LOG.replace("STOP late=1 ms=3200",
                               f"STOP_ORIGIN arm_ms=2000 input_ms={ms}\nSTOP late=1 ms=3200")

        runs = scenarios((with_origin(2440) + with_origin(2441) + LOG).splitlines())
        exact, late, legacy = (estimate(run, 800) for run in runs)
        self.assertEqual(exact["origin"], dict(arm_ms=2000, input_ms=2440, dispatch_ms=440))
        self.assertEqual(exact["offset_ms"], 2440)
        self.assertEqual(exact["repeat_key"]["finish_ms"], 9540)
        self.assertEqual(send_window(exact)["slack_ms"], 0)
        self.assertEqual(send_window(exact)["min_kbps"], 800)
        self.assertEqual(text_quality(exact, 0.85)["after_repeat_finish_ms"], 10000)
        self.assertEqual(exact["last_serialized_text"], 0.9)
        self.assertEqual(late["last_serialized_text"], 0.7)
        self.assertEqual(legacy, estimate(self.run_data, 800, 0))
        self.assertNotIn("origin", legacy)

    def test_require_origin_and_no_manual_override(self):
        log = LOG.replace("STOP late=1 ms=3200",
                          "STOP_ORIGIN arm_ms=0 input_ms=0\nSTOP late=1 ms=3200")
        run, = scenarios(log.splitlines(), require_origin=True)
        self.assertEqual(estimate(run, 400)["offset_ms"], 0)
        for offset in (0, 1):
            with self.assertRaises(ValueError):
                estimate(run, 400, offset)
        with self.assertRaises(ValueError):
            list(scenarios((log + LOG).splitlines(), require_origin=True))

    def test_origin_position_and_request_lifetime(self):
        event = "STOP_ORIGIN arm_ms=1 input_ms=2000"
        lines = LOG.splitlines()
        run, = scenarios(lines[:1] + [event] + lines[1:])
        self.assertEqual(run["origin"]["dispatch_ms"], 1999)
        for pos in (0, 2, 3, len(lines)):
            with self.subTest(pos=pos), self.assertRaises(ValueError):
                list(scenarios(lines[:pos] + [event] + lines[pos:]))
        for invalid in ([event, event], [event + " ms=1"], ["STOP_ORIGIN"],
                        [event.replace("2000", "2001")], [event.replace("2000", "0")],
                        [event.replace("arm_ms=1", "arm_ms=-1")]):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                list(scenarios(lines[:1] + invalid + lines[1:]))

    def test_allocation_is_not_payload_rate(self):
        self.assertEqual(self.run_data["recovery_kbps"], 354)
        updated = LOG.replace("quarters=2 tail=1", "quarters=2 tail=1 kbps=600")
        self.assertIsNone(self.run_data["budget_skipped"])
        updated = updated.replace("STOP_END", "STOP_BUDGET skipped=2 limited=1\nSTOP_END")
        run, = scenarios(updated.splitlines())
        result = estimate(run, 400)
        self.assertEqual(result["recovery_kbps"], 600)
        self.assertEqual(result["kbps"], 400)
        self.assertEqual(result["budget_skipped"], 2)
        self.assertEqual(result["budget_limited"], 1)
        self.assertEqual(result["frames"][-1]["finish_ms"], 10000)

    def test_separate_tail(self):
        self.assertEqual(estimate(self.run_data, 800)["last_serialized_text"], 0.9)
        result = estimate(self.run_data, 800, include_tail=True)
        self.assertEqual(result["last_serialized_text"], 0.95)
        self.assertEqual(result["refinement_bytes"], 55000)
        self.assertEqual(result["repeat_key"], estimate(self.run_data, 800)["repeat_key"])
        with self.assertRaises(ValueError):
            estimate(dict(self.run_data, tail=False), 800, include_tail=True)

    def test_repeat_key_behind_earlier_refinement(self):
        # A 50 KB delta ready at 4.85 s keeps the FIFO busy until 5.85 s.
        run = stop_with_early_delta()
        self.assertEqual(estimate(run, 400, 500)["repeat_key"], dict(
            refinement_bytes_before=50000, refinement_bytes_after=45000,
            queue_ms=750, finish_ms=10350, first_refinement_ms=7100,
            first_refinement_finish_ms=11250))
        self.assertEqual(estimate(run, 1600)["repeat_key"]["queue_ms"], 0)

    def test_refinement_budget_survives_another_key(self):
        run = stop_with_early_delta()
        self.assertEqual(refinement_usage(run, 90000), dict(
            limit_bytes=90000, used_bytes=95000, over_bytes=5000, first_over_ms=7100))
        # Keep the first crossing even if several frames exceed the total.
        self.assertEqual(refinement_usage(run, 0), dict(
            limit_bytes=0, used_bytes=95000, over_bytes=95000, first_over_ms=4850))

    def test_exact_budget_excludes_driver_tail_and_counts_late_frames(self):
        result = estimate(self.run_data, 1, include_tail=True)
        self.assertIsNone(result["last_serialized_text"])
        self.assertEqual(result["refinement_bytes"], 55000)
        self.assertEqual(refinement_usage(result, 45000), dict(
            limit_bytes=45000, used_bytes=45000, over_bytes=0, first_over_ms=None))
        with self.assertRaises(ValueError):
            refinement_usage(result, -1)

    def test_budget_without_repeat_key(self):
        run = ordinary_stop()
        self.assertEqual(refinement_usage(run, 44000), dict(
            limit_bytes=44000, used_bytes=45000, over_bytes=1000, first_over_ms=7100))

    def test_send_window_excludes_driver_tail(self):
        for tail in (False, True):
            result = estimate(self.run_data, 400, include_tail=tail)
            self.assertEqual(send_window(result), dict(
                key_bytes=210000, refinement_bytes=45000, total_bytes=255000,
                slack_ms=0, min_kbps=400))
        shifted = send_window(estimate(self.run_data, 400, offset_ms=1))
        self.assertEqual(shifted["slack_ms"], -1)
        self.assertEqual(shifted["min_kbps"], 401)

    def test_min_rate_accounts_for_idle_time_and_queued_frames(self):
        # At 4.85 s, 295 KB still need to fit in 5.15 s, including the
        # second IDR. Without that queue only the 45 KB at 7.11 s binds.
        for run, rate in [(stop_with_early_delta(), 459), (ordinary_stop(), 125)]:
            for kbps in (rate - 1, rate):
                result = estimate(run, kbps)
                self.assertEqual(send_window(result)["min_kbps"], rate)
                self.assertEqual(result["frames"][-1]["on_time"], kbps == rate)

    def test_frame_ready_at_or_after_deadline(self):
        for offset in (0, 1):
            result = estimate(ordinary_stop(), 1000, offset, deadline_ms=7110)
            window = send_window(result)
            self.assertIsNone(window["min_kbps"])
            self.assertEqual(window["slack_ms"], -360 - offset)

    def test_explicit_repeat_time_must_match_key(self):
        log = LOG.replace("tail=1\n", "tail=1 kbps=354 repeat_ms=6100\n", 1)
        log = log.replace("ms=5000", "ms=6100").replace("ready_us=5100000", "ready_us=6110000")
        run, = scenarios(log.splitlines())
        self.assertEqual(estimate(run, 800)["repeat_key"]["finish_ms"], 8110)
        for ms in (0, 5000, 8001):
            with self.subTest(ms=ms), self.assertRaises(ValueError):
                list(scenarios(log.replace("repeat_ms=6100", f"repeat_ms={ms}").splitlines()))
        with self.assertRaises(ValueError):
            list(scenarios(log.replace("late=1", "late=0").splitlines()))

    def test_text_floor_lost_and_restored(self):
        # 110 to 7100 ms, then 7560 to 10000 ms. The tail cannot contribute.
        for tail in (False, True):
            result = estimate(self.run_data, 800, include_tail=tail)
            self.assertEqual(text_quality(result, 0.75), dict(
                floor=0.75, first_finish_ms=110, after_repeat_finish_ms=7560,
                at_or_above_ms=9430))
            self.assertIsNone(text_quality(result, 0.95)["first_finish_ms"])
            self.assertEqual(text_quality(result, 0.70)["after_repeat_finish_ms"], 7100)

    def test_text_floor_exact_deadline_and_late_repeat(self):
        self.assertEqual(text_quality(estimate(self.run_data, 400), 0.85), dict(
            floor=0.85, first_finish_ms=10000, after_repeat_finish_ms=10000,
            at_or_above_ms=0))
        result = estimate(self.run_data, 400, offset_ms=100, deadline_ms=9000)
        self.assertEqual(text_quality(result, 0.75), dict(
            floor=0.75, first_finish_ms=310, after_repeat_finish_ms=None,
            at_or_above_ms=8690))
        self.assertIsNone(text_quality(estimate(ordinary_stop(), 800), 0.85)["after_repeat_finish_ms"])
        for floor in (-0.1, 1.1, float("nan")):
            with self.assertRaises(ValueError):
                text_quality(result, floor)

    def test_repeat_key_without_in_window_recovery(self):
        log = [line.replace("frames=4", "frames=3")
               for line in LOG.splitlines() if "ms=7100" not in line]
        run, = scenarios(log)
        self.assertEqual(estimate(run, 400, include_tail=True)["repeat_key"], dict(
            refinement_bytes_before=0, refinement_bytes_after=0,
            queue_ms=0, finish_ms=9100, first_refinement_ms=None,
            first_refinement_finish_ms=None))

    def test_ordinary_stop_has_no_repeat_key(self):
        run = ordinary_stop()
        self.assertIsNone(estimate(run, 400)["repeat_key"])

    def test_too_late_or_invalid(self):
        self.assertIsNone(estimate(self.run_data, 1)["last_serialized_text"])
        for kbps, offset in [(0, 0), (400, -1), (400, 10000)]:
            with self.assertRaises(ValueError):
                estimate(self.run_data, kbps, offset)

    def test_complete_runs_only(self):
        self.assertEqual(len(list(scenarios((LOG + LOG).splitlines()))), 2)
        for old, new in [("STOP_END frames=4", ""), ("frames=4", "frames=3"),
                         ("ready_us=7110000", "ready_us=5000000"), ("bytes=45000", "bytes=0"),
                         ("ms=5000 key=1", "ms=5000 key=0"), ("tail=1 ready", "tail=0 ready"),
                         (" ready_us=10000", "")]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                list(scenarios(LOG.replace(old, new).splitlines()))


if __name__ == "__main__":
    unittest.main()
