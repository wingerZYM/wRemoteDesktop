"""Offline test data only. No Windows desktop, private controller or guest required."""
import contextlib
import csv
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from field_results import check_fields, digest
from release_review import markdown, review
from windows_vm_acceptance import cases, main


def sha(value):
    return hashlib.sha256(value.encode("utf-8")).hexdigest()


def lines(rows):
    return "".join(json.dumps(r) + "\n" for r in rows)


class VMReviewTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.ledger = self.root / "ledger"
        self.ledger.mkdir()
        (self.ledger / "runs.jsonl").touch()
        self.proof = self.ledger / "assisted.json"
        self.plan = dict(baselines={"138": 16, "159": 16}, platforms=["win-x64"],
                         cases={}, sha256={"NOTES.md": sha("notes")})
        self.exes = {}
        packages = []
        checklist = []
        for base in self.plan["baselines"]:
            new, old = "n" + base, "o" + base
            self.exes[new], self.exes[old] = sha(new), sha(old)
            packages.append(dict(platform="win-x64", baseline=base,
                                 archive=new, archive_sha256=sha("zip-" + new),
                                 rollback=old, rollback_sha256=sha("zip-" + old),
                                 executable_sha256=sha(new), rollback_executable_sha256=sha(old)))
            for i in range(1, 17):
                case = f"{base}-{i:02}"
                checklist.append(dict(基线=base, 平台或功能="test", 设备和条件="check", 角色方向="pair",
                                      预期结果="test", 状态="待协测"))
                self.plan["cases"][case] = ({"win-x64-host": ["win-x64", "old:win-x64"]} if i == 15 else
                                            {"win-x64-viewer": ["old:win-x64", "win-x64"]} if i == 16 else
                                            {"device": ["win-x64", "*"]})
        for filename, rows in (("packages.csv", packages), ("R3.csv", checklist)):
            p = self.root / filename
            with p.open("w", encoding="utf-8", newline="") as stream:
                writer = csv.DictWriter(stream, list(rows[0]))
                writer.writeheader()
                writer.writerows(rows)
            self.plan["sha256"][filename] = digest(p)
        self.pin()

    def pin(self):
        if self.proof.exists():
            self.plan["sha256"]["assisted"] = digest(self.proof)
        path = self.ledger / "plan.json"
        path.write_text(json.dumps(self.plan))
        (self.root / "SHA256SUMS").write_text(f"{digest(path)}  ledger/plan.json\n")

    def controller(self, task):
        log = ["Worker", "Request " + task, "Host=testA Viewer=testB"]
        log.extend(f"Selected client {key} {h}" for key, h in self.exes.items() if key.startswith("n"))
        endpoints = [[], []]
        marks = [{"event": "start"}, {"event": "offline_ok"}, {"event": "session_reused"}]
        for i, (a, b, mode) in enumerate(cases(task), 1):
            marks.append(dict(event="auto_transfer", plan=sha(task + str(i))))
            for idx, binary in enumerate((a, b)):
                row = dict(case=i, binary=binary, action=mode, connected=1, exit=1,
                           ice="udp", exe=sha(binary), group="env-abcdeabcdeabcdef")
                if idx:
                    row.update(accepted=1, frame=1, draws=[19, 7])
                else:
                    row.update(prompt=1, stop=1, revoked=1, oldInvalid=1)
                if task in "FH":
                    data = hashlib.shake_256(f"wRD-2.3.9-{binary[1:]}-{mode}".encode()).digest(512017)
                    row.update(rejected=1, cancelled=1, saved=1, bytes=len(data),
                               sha256=hashlib.sha256(data).hexdigest(), inputRecovered=1, clean=1)
                else:
                    both = mode == "both" and task in "ABCD"
                    receive = mode in ("both", "receive" if binary.startswith("n") else "send")
                    row.update(chat=1, files=int(both), copy=1, clip="received" if receive else "unchanged")
                    if both:
                        row.update(returned=1, withdrawn=1)
                        row.update(dict(sentFile=1) if idx else
                                   dict(offer=1, clean=1, unread=int(a.startswith("n"))))
                    if task in "ST":
                        row.update(oldExe=sha("o" + binary[1:]), oldStarted=1, settingSaved=1, reopened=1,
                                   rollback=1, retained=1, diagnosed=1, licensed=1, restored=1)
                endpoints[idx].append(row)
            steps = 8 if task in "FH" else 7 if both else 4
            log.extend(f"Both completed sync{i}{j}" for j in range(1, steps + 1))
        for rows, role, label in zip(endpoints, ["host", "viewer"], ["testA", "testB"]):
            rows.append(dict(source="assisted", restored=1))
            raw = lines(rows)
            (self.root / f"{task}.{role}.jsonl").write_bytes(raw.encode())
            log.extend(label + " " + e for e in [
                "console=ready", "one-shot launcher removed",
                "identity matched. Media, settings, unlocked console and .stop OK",
                f"report SHA256 {sha(raw)}, last event=complete, status=OK",
                "helper and per-user test files removed; no client, server or listener",
                "temporary firewall rules removed"])
            log.extend(f"{label} verified {key} client {h}" for key, h in self.exes.items())
        log.append("Completed")
        (self.root / f"{task}.log").write_text("\n".join(log))
        marks.extend(dict(event=v) for v in ("cleanup", "cleaned", "finished"))
        (self.root / f"{task}.marks.jsonl").write_text(lines([dict(m, tick_ms=ord(task)*100+i)
                                                            for i, m in enumerate(marks)]))

    def run_import(self, tasks):
        argv = ["windows_vm_acceptance", "--inputs", str(self.root), "--ledger", str(self.ledger),
                "--reports", str(self.root), "--runs", *tasks]
        with patch("sys.argv", argv), contextlib.redirect_stdout(io.StringIO()):
            main()

    def prepare(self, tasks):
        for task in tasks:
            self.controller(task)
        self.run_import(tasks)
        self.pin()
        return check_fields(self.root, self.ledger)

    def test_all_jobs_preserve_source_and_only_credit_legacy_slots(self):
        catalog = self.prepare("FHXABCDST")
        passed = [k for k, checks in catalog.checks.items() if checks[0].status == "passed"]
        self.assertEqual(passed, ["138-15", "138-16", "159-15", "159-16"])
        self.assertFalse(catalog.calls)
        new = dict(version="2.3.9", builds={b: dict(windows_signing="test", macos_signing="test")
                                            for b in self.plan["baselines"]})
        report = review(catalog, {}, new, dict(version="2.3.8"))
        self.assertEqual(report["overall"], "待协测")
        self.assertIn("授权双机功能验收", markdown(report))
        self.assertEqual(sum(j["count"] for j in report["assisted"]), 26)
        self.assertEqual(len(report["interop"]["assisted"]["complete_groups"]), 1)
        self.assertFalse(report["interop"]["field"]["complete_groups"])
        self.assertTrue(all(i["assisted"] for p in report["packages"] for i in p["checks"]["passed"]))

    def test_three_modes_do_not_pass_and_omitted_proof_fails(self):
        catalog = self.prepare("ABCD")
        self.assertTrue(all(c.status == "pending" for group in catalog.checks.values() for c in group))
        self.proof.unlink()
        with self.assertRaisesRegex(ValueError, "VM evidence"):
            check_fields(self.root, self.ledger)

    def test_rejects_swapped_roles_wrong_versions_and_missing_behavior(self):
        self.prepare("XAFS")
        original = self.proof.read_text()
        for index, change in [
                (0, dict(exe=sha("n138"))), (0, dict(binary="o159")), (0, dict(group="env-ffffffffffffffff")),
                (0, dict(frame=0)), (0, dict(draws=[5, 0])), (0, dict(chat=True)),
                (1, dict(clip="received")), (2, dict(bytes=1)), (2, dict(sha256=sha("wrong"))),
                (2, dict(inputRecovered=0)), (3, dict(oldExe=sha("n159"))), (3, dict(retained=0))]:
            data = json.loads(original)
            endpoint = data["jobs"][index]["viewer"]
            rows = list(map(json.loads, endpoint["jsonl"].splitlines()))
            rows[0].update(change)
            endpoint["jsonl"] = lines(rows)
            endpoint["sha256"] = sha(endpoint["jsonl"])
            self.proof.write_text(json.dumps(data))
            self.pin()
            with self.subTest(index=index, change=change), self.assertRaises(ValueError):
                check_fields(self.root, self.ledger)

    def test_requires_controller_cleanup_and_matching_receipts(self):
        self.controller("X")
        path = self.root / "X.log"
        before = path.read_text()
        for marker in ("report SHA256", "temporary firewall rules removed", "Completed",
                       "Both completed sync21", "testB verified o138", "Selected client n159"):
            path.write_text(before.replace(marker, "missing"))
            with self.subTest(marker=marker), self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                self.run_import("X")
            self.assertFalse(self.proof.exists())

    def test_unpinned_or_duplicate_records_are_rejected(self):
        self.controller("X")
        self.run_import("X")
        with self.assertRaisesRegex(ValueError, "VM evidence"):
            check_fields(self.root, self.ledger)
        data = json.loads(self.proof.read_text())
        data["jobs"] *= 2
        self.proof.write_text(json.dumps(data))
        self.pin()
        with self.assertRaisesRegex(ValueError, "duplicate"):
            check_fields(self.root, self.ledger)


if __name__ == "__main__":
    unittest.main()
