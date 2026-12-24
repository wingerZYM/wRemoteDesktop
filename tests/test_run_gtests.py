"""Checks of the Python transport and XML reader, independent of a build."""
import io
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import unittest

from field_results import Check
from gtest_evidence import serialize, supplemental_calls
from run_gtests import invoke, results, summarize


def xml(body="", state="completed", count=1, failures=0):
    return io.StringIO(f'''<testsuites tests="{count}" disabled="0" failures="{failures}" errors="0">
        <testsuite><testcase classname="ReleaseSlot" name="Case_159_01" status="run"
        result="{state}">{body}</testcase></testsuite></testsuites>''')


class ReportTest(unittest.TestCase):
    def test_expected_names_and_nonempty_results(self):
        ok = results(xml(), {"ReleaseSlot.Case_159_01"})
        self.assertEqual(summarize([dict(cases=ok)])["code"], 0)
        with self.assertRaises(ValueError):
            results(xml(), {"ReleaseSlot.Case_138_01"})
        with self.assertRaises(ValueError):
            results(xml(count=0))
        with self.assertRaises(ValueError):
            results(xml(failures=1))
        self.assertEqual(summarize([])["code"], 1)

    def test_skip_and_scoped_deferral_are_not_passes(self):
        for label in ("pending", "deferred"):
            body = f'<skipped/><properties><property name="verdict" value="{label}"/></properties>'
            cases = results(xml(body, "skipped"))
            summary = summarize([dict(cases=cases)])
            self.assertEqual(summary["code"], 2)
            self.assertEqual(summary["groups"]["ReleaseSlot"], {label: 1})
            with self.assertRaises(ValueError):
                results(xml(body.replace("<skipped/>", "")))

    def test_failure_and_blocked_win_over_pending(self):
        for label in ("failed", "blocked"):
            body = f'<failure/><properties><property name="verdict" value="{label}"/></properties>'
            cases = results(xml(body, failures=1))
            summary = summarize([dict(cases=cases), dict(cases={"other": "pending"})])
            self.assertEqual(summary["code"], 1)
            self.assertEqual(summary["counts"][label], 1)

    def test_missing_process_or_stale_report_never_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = SimpleNamespace(output=Path(tmp), shuffle=False, timeout=1)
            (args.output / "old.xml").write_text(xml().getvalue())
            failed = invoke(args.output / "missing", "old", [], args)
            self.assertIn("error", failed)
            self.assertEqual(summarize([failed])["code"], 1)

    def test_timeout(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = SimpleNamespace(output=Path(tmp), shuffle=False, timeout=0.05)
            if sys.platform == "win32":
                self.skipTest("needs executable shebang")
            script = args.output / "slow"
            script.write_text(f"#!{sys.executable}\nimport time\ntime.sleep(10)\n")
            script.chmod(0o700)
            report = invoke(script, "slow", [], args)
            self.assertIn("timed out", report["error"])
            self.assertEqual(summarize([report])["code"], 1)


class EvidenceTest(unittest.TestCase):
    def setUp(self):
        check = Check("159-01", "host", "first", "second", ("first", "second"),
                      [dict(result="passed", id="one"), dict(result="failed", id="two")], True)
        self.catalog = SimpleNamespace(
            plan=dict(baselines={"159": 1, "138": 1}),
            packages=dict(first=dict(baseline="159", rollback="oldA"),
                          second=dict(baseline="138", rollback="oldB")),
            checks={"159-01": [check]},
            calls=[dict(host="first", viewer="second", signaling_group="lab")],
            assisted=dict(calls=[dict(host="oldA", viewer="first", signaling_group=None)]))

    def test_export_observations_instead_of_verdict(self):
        rows, slots = serialize(self.catalog, {("159-01", "host", "first"): "proof"})
        self.assertEqual(rows, ["1 2", "Case_159_01_host 1 1 0 1 2 1", "field 1 AB", "assisted 0 aA"])
        self.assertEqual(slots["Case_159_01_host"]["runs"], ["one", "two"])

    def test_duplicate_names_rejected(self):
        self.catalog.checks["159-01"] *= 2
        with self.assertRaises(ValueError):
            serialize(self.catalog, {})

    def test_wrong_review_pin_rejected(self):
        self.catalog.assisted.clear()
        args = SimpleNamespace(closeout=["batch", "pin"], review=[__file__, "invalid"])
        with self.assertRaisesRegex(ValueError, "digest"):
            supplemental_calls(self.catalog, args, {}, None, None)


if __name__ == "__main__":
    unittest.main()
