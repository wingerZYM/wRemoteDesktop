import contextlib
import io
import json
import unittest
from unittest.mock import patch

import field_results
import release_review
from field_results import digest
from release_review import markdown, read_approvals, review, verify_archives
from test_field_results import FieldFixture, save


class ReviewTest(FieldFixture, unittest.TestCase):
    def setUp(self):
        super().setUp()
        self.grants = self.log / "decisions.jsonl"
        self.manifests = verify_archives(self.audit(), self.root, self.new, self.old)

    def decision(self, package=None):
        package = package or self.win
        data = dict(case="159-01", slot="win-host", package=package, sha256=self.hashes[package],
                    approved_by="reviewer", time="2026-12-20T14:00:00+08:00",
                    reason="device unavailable", resume="device available")
        proof = self.proofs / "approval.json"
        save(proof, dict(data, decision="approved-deferral"))
        return dict(data, evidence=proof.name, evidence_sha256=digest(proof))

    def evaluate(self, catalog):
        return review(catalog, read_approvals(catalog, self.log, self.grants), *self.manifests)

    def test_both_commands_check_scope_before_writing(self):
        slots = self.plan["cases"]["159-01"]
        slots["win-viewer"] = ["mac-x64", "win-x64"]
        self.plan["switch_cases"] = ["159-02"]
        self.pin_plan()
        original = (self.log / "plan.json").read_text()
        self.assertEqual(len(self.audit().checks["159-01"]), 2)
        for change in ("remove", "swap", "switch"):
            plan = json.loads(original)
            slots = plan["cases"]["159-01"]
            if change == "remove":
                del slots["win-viewer"]
            elif change == "swap":
                slots["win-host"].reverse()
            else:
                del plan["switch_cases"]
            save(self.log / "plan.json", plan)
            dest = self.root / "unused"
            for tool, extra in ((field_results, []), (release_review, [
                    "--candidate", str(self.new), "--rollback", str(self.old)])):
                argv = [tool.__name__, "--inputs", str(self.root), "--ledger", str(self.log),
                        "--output", str(dest), *extra]
                with self.subTest(change=change, tool=tool.__name__), patch("sys.argv", argv), \
                        contextlib.redirect_stderr(io.StringIO()) as errors:
                    with self.assertRaises(SystemExit):
                        tool.main()
                    self.assertIn("SHA256SUMS", errors.getvalue())
                    self.assertFalse(dest.exists())

    def test_no_implicit_approval(self):
        catalog = self.audit()
        save(self.grants, self.decision())
        report = review(catalog, read_approvals(catalog, self.log, None), *self.manifests)
        self.assertTrue(all(p["outcome"] == "待协测" for p in report["packages"]))
        self.assertIn(self.rollback, markdown(report))
        self.assertIn("暂停连接", markdown(report))
        win, mac = self.evaluate(catalog)["packages"]
        self.assertEqual(len(win["checks"]["deferred"]), 1)
        self.assertEqual(len(win["checks"]["pending"]), 2)
        self.assertFalse(mac["checks"]["deferred"])

    def test_blocker_and_failure_take_priority(self):
        for status in ("blocked", "failed"):
            save(self.grants, self.decision())
            failed = self.attempt(result=status)
            failed.update(first_failure="frame", next="reproduce")
            catalog = self.audit(failed, self.attempt(run="retest"))
            for package in self.evaluate(catalog)["packages"]:
                self.assertEqual(package["outcome"], "需修复")
                self.assertFalse(package["checks"]["deferred"])
                self.assertEqual(package["checks"][status][0]["runs"], ["run-A", "retest"])

    def test_review_when_remaining_item_explicitly_deferred(self):
        expiry = self.attempt("159-02", "expiry")
        old = self.attempt("159-04", "old")
        old["viewer"] = self.endpoint(self.rollback, "B")
        save(self.grants, self.decision())
        win, mac = self.evaluate(self.audit(expiry, old))["packages"]
        self.assertEqual(win["outcome"], "可提交发布评审")
        self.assertEqual(mac["outcome"], "待协测")

    def test_incomplete_or_unrelated_decisions(self):
        catalog = self.audit()
        row = self.decision()
        for patch in (dict(slot="old"), dict(case="159-02"), dict(sha256="c"*64),
                      dict(package=self.mac), dict(approved_by=""), dict(reason="")):
            save(self.grants, dict(row, **patch))
            with self.subTest(patch=patch), self.assertRaises(ValueError):
                self.evaluate(catalog)
        self.grants.write_text((json.dumps(row) + "\n")*2)
        with self.assertRaises(ValueError):
            self.evaluate(catalog)

    def test_bad_archives_and_manifest(self):
        catalog = self.audit()
        for path in (self.old / self.rollback, self.new / self.mac, self.new / "BUILD_INFO.json",
                     self.root / "NOTES.md"):
            original = path.read_bytes()
            path.write_bytes(original[::-1])
            with self.subTest(path=path), self.assertRaises(ValueError):
                verify_archives(catalog, self.root, self.new, self.old)
            path.write_bytes(original)
        catalog.packages[self.win]["rollback"] = self.rollback.replace("win-x64", "mac-x64")
        with self.assertRaises(ValueError):
            verify_archives(catalog, self.root, self.new, self.old)
