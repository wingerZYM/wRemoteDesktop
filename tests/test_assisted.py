from contextlib import redirect_stderr
import io
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from assisted import Refused, arguments, authorized, digest
from assisted_upload import check_pair, SAMPLE, SAMPLE_SHA256
from test_field_results import FieldFixture
from test_session_report import timed_call
from verify_assisted import RENEW_HOLD, review_overlap, verify


class AuthorizationTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        folder = Path(temp.name)
        file = folder / "fixture"
        file.write_bytes(b"test-only")
        self.tasks = {"fixed": 120}
        self.programs = {"client": file.name}
        self.args = SimpleNamespace(output=folder / "report", authorize="fixed",
                                    client=file, client_sha256=digest(file))
        self.enterContext(redirect_stderr(io.StringIO()))

    def run_once(self):
        return authorized(self.args, self.tasks, self.programs)

    def audit(self):
        return [json.loads(s) for s in self.args.output.read_text().splitlines()]

    def test_requires_explicit_fixed_task(self):
        for flags in ([], ["--authorize", "custom"], ["--auth", "fixed"]):
            argv = ["test", "--client", "fixture", "--client-sha256", self.args.client_sha256,
                    "--output", str(self.args.output), *flags]
            with patch("sys.argv", argv), self.assertRaises(SystemExit):
                arguments(self.tasks, self.programs)
        self.assertFalse(self.args.output.exists())

    def test_hash_mismatch_prevents_launch(self):
        self.args.client.write_bytes(b"other")
        with self.assertRaisesRegex(Refused, "unexpected-client"), self.run_once():
            self.fail("unreviewed executable")
        self.assertEqual([r["event"] for r in self.audit()], ["stopped"])

    def test_explicit_scope_ends_on_cleanup_and_output_is_exclusive(self):
        with self.run_once() as (run, root):
            self.assertTrue(run.paths["client"].is_relative_to(root))
            self.assertFalse(run.paths["client"].samefile(self.args.client))
            self.assertEqual(digest(run.paths["client"]), self.args.client_sha256)
        self.assertFalse(root.exists())
        self.assertTrue(self.args.client.exists())
        with self.assertRaisesRegex(Refused, "authorization-ended"):
            run.check()
        with self.assertRaises(FileExistsError), self.run_once():
            self.fail("reused report")
        self.assertTrue(self.audit()[-1]["cleaned"])

    def test_stop_and_expiry_always_clean_up(self):
        for reason, field in (("local-stop", None), ("expired", "deadline"), ("expired", "wall_deadline")):
            self.args.output = self.args.output.with_name(str(field))
            with self.subTest(reason=reason, field=field), self.assertRaisesRegex(Refused, reason):
                with self.run_once() as (run, root):
                    if field:
                        setattr(run, field, 0)
                    else:
                        run.stop.touch()
                    run.check()
            self.assertFalse(root.exists())
            self.assertEqual(self.audit()[-1]["reason"], reason)
            self.assertTrue(self.audit()[-1]["cleaned"])

    def test_exception_does_not_export_raw_text(self):
        with self.assertRaises(RuntimeError), self.run_once():
            raise RuntimeError("private-value")
        self.assertNotIn("private-value", self.args.output.read_text())
        self.assertEqual(self.audit()[-1]["event"], "stopped")


class EvidenceTest(FieldFixture, unittest.TestCase):
    def test_assistance_is_never_field_evidence(self):
        with self.assertRaises(ValueError):
            self.audit(dict(self.attempt(), source="assisted"))

    def test_both_actual_digests_and_approval_must_match(self):
        pair = f"{len(SAMPLE)} {SAMPLE_SHA256.upper()}"
        source, saved = "UPLOAD_SENT\nsource " + pair, "UPLOAD_SAVED\nsaved " + pair
        canceled, rejected = "UPLOAD_CANCELED\nsource " + pair, "UPLOAD_CANCELED\nrejected"
        self.assertTrue(check_pair("success", source, saved, True)["saved"])
        self.assertFalse(check_pair("reject", canceled, rejected, False)["saved"])
        for item in (("success", source, saved, False), ("reject", canceled, rejected, True),
                     ("reject", canceled, saved, False), ("success", source, source, True),
                     ("success", canceled, saved, True), ("reject", source, rejected, False),
                     ("success", source, saved + "\nunrelated", True),
                     ("success", source, saved[:-1], True), ("success", source[:-1], saved, True)):
            with self.subTest(item=item), self.assertRaises(Refused):
                check_pair(*item)


def reminder(expire):
    task = "expire" if expire else "renew"
    sample = timed_call(expire=expire, duration=RENEW_HOLD)
    rows = sample[1:-2]
    prompt = next(i for i, row in enumerate(rows) if row["event"] == "prompt")
    rows[prompt:prompt] = [dict(rows[prompt], event=name, seconds=1770)
                           for name in ("file_pending", "input_paused")]
    paused = next(i for i, r in enumerate(rows) if r["event"] == "input_paused" and r["seconds"] >= 1800)
    rows.insert(paused + 1, dict(rows[paused], event="overlap"))
    if expire:
        index = next(i for i, row in enumerate(rows) if row["event"] == "expired")
        rows[index:index] = [dict(rows[index], event=name, seconds=2070)
                             for name in ("both_pending", "input_paused")]
    else:
        index = next(i for i, row in enumerate(rows) if row["event"] == "continued")
        rows[index + 1:index + 1] = [dict(rows[index], event=name)
                                     for name in ("input_paused", "file_withdrawn")]
    rows.append(dict(rows[-1], event="file_not_saved"))
    data = review_overlap(task, rows)
    rows.insert(prompt + 3, dict(event="button_ready", after_prompt_ms=0, seconds=1799))
    rows.insert(0, dict(event="authorized", programs={r: "a"*64 for r in ("host", "viewer", "server")},
                        authorized_at="2026-12-20T14:00:00+08:00", manual_steps=1,
                        expires_at=f"2026-12-20T14:{40 if expire else 35}:00+08:00", seconds=0))
    end = rows[-1]["seconds"]
    rows += [dict(event="verified", seconds=end, **data), dict(event="session_closed", seconds=end),
             dict(event="complete", seconds=end, cleaned=True)]
    return [dict(source="assisted", task=task, elapsed_ms=r["seconds"] * 1000, **r) for r in rows]


class ReportTest(unittest.TestCase):
    def test_rejects_extended_authorization_and_compressed_clock(self):
        rows = reminder(False)
        rows[0]["expires_at"] = "2026-12-20T14:40:00+08:00"
        with self.assertRaisesRegex(Refused, "outside-authorization"):
            verify(rows)
        rows = reminder(True)
        for row in rows:
            row["elapsed_ms"] //= 2
        with self.assertRaisesRegex(Refused, "invalid-session-clock"):
            verify(rows)

    def test_requires_complete_timeline_and_button_observation(self):
        for expire in (True, False):
            rows = reminder(expire)
            self.assertEqual(verify(rows)["expiries"], int(expire))
            for key in ("file_pending", "prompt", "button_ready", "overlap", "input_paused",
                        "reaped", "file_not_saved", "complete"):
                with self.subTest(key=key), self.assertRaises(Refused):
                    verify([r for r in rows if r["event"] != key])

    def test_mixed_or_stopped_records_do_not_pass(self):
        for change in (dict(source="field"), dict(task="files"), dict(elapsed_ms=-1),
                       dict(event="stopped"), dict(cleaned=False)):
            rows = reminder(False)
            rows[-1].update(change)
            with self.subTest(change=change), self.assertRaises(Refused):
                verify(rows)
