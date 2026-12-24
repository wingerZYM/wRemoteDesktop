import json
from types import SimpleNamespace
import unittest

from field_results import digest
from interop_coverage import describe, interop
from release_review import review, verify_archives
from test_field_results import FieldFixture, save


class DirectionTest(unittest.TestCase):
    def setUp(self):
        self.catalog = SimpleNamespace(
            plan={"baselines": ["159", "138"]}, calls=[], unverified=[],
            packages={b: dict(baseline=b, rollback="old" + b) for b in ("159", "138")})
        self.current = [("159", "159"), ("138", "138"), ("159", "138"), ("138", "159")]
        self.prior = [("159", "old159"), ("old159", "159"), ("138", "old138"), ("old138", "138")]

    def add(self, pairs, group="env-A"):
        for host, viewer in pairs:
            self.catalog.calls.append(dict(id=str(len(self.catalog.calls)), host=host, viewer=viewer,
                                           signaling_group=group))

    def test_missing_reverse_cannot_be_filled_from_another_group(self):
        self.add(self.prior + self.current[:-1] + [("159", "138")])
        self.add([("138", "159")], "env-B")
        self.add([("138", "159")], None)
        report = interop(self.catalog)
        field = report["field"]
        self.assertEqual(field["missing_by_group"]["env-A"], ["138 → 159"])
        self.assertEqual(len(field["unknown_group"]), 1)
        self.assertFalse(field["complete_groups"])
        self.assertIn("env-A 组缺 138 → 159", "\n".join(describe(report)))
        self.add([("138", "159")])
        self.assertEqual(interop(self.catalog)["field"]["complete_groups"], ["env-A"])

    def test_old_only_does_not_supply_current_pairs(self):
        self.add(self.prior + [("old159", "138"), ("138", "old159")])
        self.assertCountEqual(interop(self.catalog)["field"]["missing_by_group"]["env-A"],
                              [" → ".join(pair) for pair in self.current])

    def test_crossed_previous_build_does_not_replace_same_baseline(self):
        self.add(self.current + self.prior[:-1] + [("old159", "138")])
        self.assertEqual(interop(self.catalog)["field"]["missing_by_group"]["env-A"], ["旧138 → 138"])


class EvidenceTest(FieldFixture, unittest.TestCase):
    def test_first_frame_and_program_hashes_are_bound_to_roles(self):
        row = self.attempt()
        for patch in (dict(host_executable_sha256=self.hashes[self.win]),
                      dict(viewer_executable_sha256=self.exes[self.win]), dict(first_frame=1),
                      dict(signaling_group="env-A123456789012"), dict(signaling_group="https://x"),
                      dict(address="discard-me")):
            with self.subTest(patch=patch), self.assertRaises(ValueError):
                self.audit(self.connected(row, **patch))
        path = self.proofs / row["evidence"]
        self.connected(row)
        data = json.loads(path.read_text())
        del data["interop"]["signaling_group"]
        save(path, data)
        catalog = self.audit(dict(row, evidence_sha256=digest(path)))
        self.assertEqual(interop(catalog)["field"]["unknown_group"], [row["id"]])

    def test_only_verified_successful_pairs_count_once(self):
        self.plan["cases"]["159-01"]["alias"] = ["@", "@"]
        self.pin_plan()
        failed = self.attempt("159-02", "fail", "blocked")
        failed.update(first_failure="stop", next="retest")
        panel = self.attempt("159-03", "panel")
        panel.update(host=self.endpoint(self.mac, "B"), viewer=None)
        case = self.audit(self.connected(self.attempt()), self.attempt(run="unverified"),
                          self.connected(failed), panel)
        self.assertEqual([c["id"] for c in case.calls], ["run-A"])
        self.assertEqual(case.unverified, ["unverified"])

    def test_all_slots_pass_but_group_gap_holds_batch(self):
        self.plan["cases"]["159-04"]["reverse"] = ["old:win-x64", "win-x64"]
        self.pin_plan()
        old = self.attempt("159-04", "old")
        old["viewer"] = self.endpoint(self.rollback, "B")
        reverse = self.attempt("159-04", "reverse")
        reverse.update(host=old["viewer"], viewer=old["host"])
        panel = self.attempt("159-03", "panel")
        panel.update(host=self.endpoint(self.mac, "B"), viewer=None)
        rows = [self.connected(self.attempt()), self.connected(self.attempt("159-02", "expiry")),
                self.connected(old), panel]
        manifests = verify_archives(self.audit(), self.root, self.new, self.old)
        report = review(self.audit(*rows, self.connected(reverse, signaling_group="env-B")), {}, *manifests)
        self.assertTrue(all(p["outcome"] == "可提交发布评审" for p in report["packages"]))
        self.assertEqual(report["overall"], "待协测")
        report = review(self.audit(*rows, self.connected(reverse)), {}, *manifests)
        self.assertEqual(report["overall"], "可提交发布评审")

    def test_isolated_hashes_determine_roles_and_never_fill_field_gaps(self):
        catalog = self.audit(self.connected(self.attempt()))
        catalog.packages[self.win]["platform"] = "linux-x64"
        folder = self.root / "calls"
        folder.mkdir()
        start = dict(event="start", rounds=1, directions=1, messages=2, signaling_group="env-A",
                     binaries=[self.exes[self.rollback], self.exes[self.win]])
        passed = dict(event="passed", round=1, host_index=0, messages=2, frames=10)

        def write(filename, *events):
            (folder / filename).write_text("".join(json.dumps(e) + "\n" for e in events))

        end = dict(event="complete")
        write("opposite-name.jsonl", start, passed, end)
        write("other.jsonl", dict(start, binaries=start["binaries"][::-1]), passed, end)
        write("same.jsonl", dict(start, binaries=[self.exes[self.win]] * 2), passed, end)
        report = interop(catalog, folder)
        self.assertEqual(report["isolated"]["complete_groups"], ["env-A"])
        self.assertEqual(report["isolated"]["calls"][0]["direction"], "旧159 → 159")
        self.assertFalse(report["field"]["complete_groups"])
        for events in ((start, passed), (start, dict(passed, host_index=1), end),
                       (dict(start, source="synthetic"), passed, end),
                       (start, dict(passed, signaling_group="env-B"), end),
                       (start, dict(passed, frames=0), end), (start, dict(passed, messages=1), end),
                       (dict(start, binaries=[self.hashes[self.win]] * 2), passed, end),
                       (start, dict(passed, event="failed"), end)):
            write("other.jsonl", *events)
            with self.subTest(events=events), self.assertRaises(ValueError):
                interop(catalog, folder)
