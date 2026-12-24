import csv
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from field_results import check_fields, digest, write_results


def save(path, data):
    path.write_text(json.dumps(data) + "\n", encoding="utf-8")


class FieldFixture:
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.log = self.root / "local"
        self.proofs = self.log / "evidence"
        self.proofs.mkdir(parents=True)
        self.runs = self.log / "runs.jsonl"
        self.runs.touch()
        self.new, self.old = self.root / "candidate", self.root / "rollback"
        packages = []
        self.hashes = {}
        self.exes = {}
        self.plan = dict(baselines={"159": 4}, platforms=["win-x64", "mac-x64"], cases={
            "159-01": {"win-host": ["win-x64", "mac-x64"]},
            "159-02": {"win-host": ["win-x64", "mac-x64"]},
            "159-03": {"panel": ["mac-x64", None]},
            "159-04": {"old": ["win-x64", "old:win-x64"]},
        }, sha256={})
        for folder, version in ((self.new, "2.3.9"), (self.old, "2.3.8")):
            folder.mkdir()
            artifacts = []
            for platform, suffix in (("win-x64", "zip"), ("mac-x64", "tar.gz")):
                archive = folder / f"wRD-{version}-159-{platform}.{suffix}"
                archive.write_text(archive.name)
                sha = self.hashes[archive.name] = digest(archive)
                exe = self.exes[archive.name] = hashlib.sha256(("exe-" + archive.name).encode()).hexdigest()
                artifacts.append(dict(name=archive.name, sha256=sha, size=archive.stat().st_size,
                                      executable_sha256=exe))
                if folder == self.new:
                    packages.append(dict(baseline="159", platform=platform, public_parent="parent",
                                         candidate_commit="rc", source_tree="tree", archive=archive.name,
                                         size=archive.stat().st_size, archive_sha256=sha, executable_sha256=exe))
                else:
                    packages[len(artifacts)-1].update(rollback=archive.name, rollback_sha256=sha,
                                                      rollback_executable_sha256=exe)
            build = dict(artifacts=artifacts, baseline="159", version=version,
                         source_revision="parent", public_base="parent", candidate_commit="rc",
                         source_tree="tree", windows_signing="unsigned", macos_signing="ad hoc")
            save(folder / "BUILD_INFO.json", dict(product="wRemoteDesktop", version=version,
                                                  builds={"159": build}))
            self.plan["sha256"][folder.name] = digest(folder / "BUILD_INFO.json")
        self.win, self.mac, self.rollback, _ = self.hashes
        with (self.root / "packages.csv").open("w", newline="") as out:
            writer = csv.DictWriter(out, list(packages[0]))
            writer.writeheader()
            writer.writerows(packages)
        with (self.root / "R3.csv").open("w", encoding="utf-8", newline="") as out:
            writer = csv.writer(out)
            writer.writerow(["基线", "平台或功能", "设备和条件", "角色方向", "预期结果", "状态"])
            for outcome in ("续期", "到期", "面板", "旧端"):
                writer.writerow(["159", "test", "test", "Host" if outcome == "面板" else "pair",
                                 outcome, "待协测"])
        (self.root / "NOTES.md").write_text("Release notes")
        for filename in ("packages.csv", "R3.csv", "NOTES.md"):
            self.plan["sha256"][filename] = digest(self.root / filename)
        self.pin_plan()

    def pin_plan(self):
        save(self.log / "plan.json", self.plan)
        sha = digest(self.log / "plan.json")
        (self.root / "SHA256SUMS").write_text(f"{sha}  local/plan.json\n")

    def endpoint(self, package, device):
        return dict(device=device, package=package, system="test", sha256=self.hashes[package])

    def attempt(self, case="159-01", run="run-A", result="passed"):
        path = self.proofs / (run + ".json")
        save(path, dict(source="field", run=run, case=case, result=result, observation="fixture"))
        return dict(case=case, id=run, time="2026-12-20T12:00:00+08:00", source="field",
                    result=result, host=self.endpoint(self.win, "A"), viewer=self.endpoint(self.mac, "B"),
                    configuration="default", cleanup="done", evidence=path.name, evidence_sha256=digest(path))

    def audit(self, *rows):
        self.runs.write_text("".join(json.dumps(row) + "\n" for row in rows))
        return check_fields(self.root, self.log)

    def interop(self, row, **overrides):
        data = dict(first_frame=True, signaling_group="env-A",
                    host_executable_sha256=self.exes[row["host"]["package"]],
                    viewer_executable_sha256=self.exes[row["viewer"]["package"]])
        data.update(overrides)
        return data

    def connected(self, row, **overrides):
        path = self.proofs / row["evidence"]
        save(path, dict(json.loads(path.read_text()), interop=self.interop(row, **overrides)))
        return dict(row, evidence_sha256=digest(path))


class FieldTests(FieldFixture, unittest.TestCase):
    def test_requires_one_external_pin_for_this_plan(self):
        manifest = self.root / "SHA256SUMS"
        valid = manifest.read_text()
        self.assertEqual(self.audit().plan_sha256, digest(self.log / "plan.json"))
        (self.log / "SHA256SUMS").write_text(valid)
        manifest.unlink()
        with self.assertRaisesRegex(ValueError, "SHA256SUMS"):
            self.audit()
        for wrong in ("", "invalid", valid.replace("local/", "other/"), valid * 2,
                      valid + valid.replace("local/", "./local/")):
            manifest.write_text(wrong)
            with self.subTest(pin=wrong), self.assertRaisesRegex(ValueError, "SHA256SUMS"):
                self.audit()

    def test_frozen_template_and_separate_outcomes(self):
        catalog = self.audit(self.attempt())
        self.assertEqual(catalog.checks["159-01"][0].status, "passed")
        self.assertEqual(catalog.checks["159-02"][0].status, "pending")
        with self.assertRaises(FileExistsError):
            write_results(catalog, self.root / "R3.csv")
        self.assertEqual(digest(self.root / "R3.csv"), self.plan["sha256"]["R3.csv"])
        (self.root / "R3.csv").write_text("edited")
        with self.assertRaises(ValueError):
            self.audit()

    def test_reject_wrong_endpoint_and_simulated_or_missing_proof(self):
        row = self.attempt()
        for patch in (dict(host=None), dict(viewer=None), dict(host=row["viewer"], viewer=row["host"]),
                      dict(viewer=dict(row["viewer"], sha256="a"*64)), dict(source="synthetic"),
                      dict(evidence="../other"), dict(evidence="missing"), dict(evidence_sha256="b"*64),
                      dict(case="159-02"), dict(cleanup=""), dict(time="not-time")):
            with self.subTest(patch=patch), self.assertRaises(ValueError):
                self.audit(dict(row, **patch))
        path = self.proofs / row["evidence"]
        save(path, dict(source="synthetic", run=row["id"], case=row["case"],
                        result="passed", observation="fixture"))
        with self.assertRaises(ValueError):
            self.audit(dict(row, evidence_sha256=digest(path)))

    def test_duplicates_and_retests(self):
        row = self.attempt()
        with self.assertRaises(ValueError):
            self.audit(row, row)
        with self.assertRaises(ValueError):
            self.audit(row, dict(row, id="other"))
        failure = self.attempt(run="run-B", result="failed")
        with self.assertRaises(ValueError):
            self.audit(failure)
        failure.update(first_failure="stop", next="investigate")
        group = self.audit(failure, row).checks["159-01"][0]
        self.assertEqual((group.status, len(group.attempts)), ("failed", 2))

    def test_host_only_and_old_peer(self):
        panel = self.attempt(case="159-03")
        panel.update(host=self.endpoint(self.mac, "B"), viewer=None)
        old = self.attempt(case="159-04", run="run-B")
        with self.assertRaises(ValueError):
            self.audit(panel, old)
        old.update(viewer=self.endpoint(self.rollback, "B"))
        catalog = self.audit(panel, old)
        self.assertEqual(catalog.checks["159-03"][0].status, "passed")
        self.assertEqual(catalog.checks["159-04"][0].targets, (self.win,))

    def test_two_way_requires_swapping_the_same_endpoints(self):
        path = self.root / "R3.csv"
        path.write_text(path.read_text().replace(",pair,", ",双向,"))
        self.plan["sha256"]["R3.csv"] = digest(path)
        self.plan["cases"]["159-01"] = {"both": ["@", "@"]}
        self.pin_plan()
        a, b = self.attempt(), self.attempt(run="run-B")
        self.assertEqual(self.audit(a, b).checks["159-01"][0].status, "pending")
        b.update(host=a["viewer"], viewer=a["host"])
        self.assertEqual(self.audit(a, b).checks["159-01"][0].status, "passed")
        self.assertEqual(self.audit(self.connected(a), self.connected(b, signaling_group="env-B"))
                         .checks["159-01"][0].status, "pending")
        self.assertEqual(self.audit(self.connected(a), self.connected(b))
                         .checks["159-01"][0].status, "passed")
