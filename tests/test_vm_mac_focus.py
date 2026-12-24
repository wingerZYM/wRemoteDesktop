from pathlib import Path
import tempfile
import unittest

from vm_mac_focus import ordered, verify_keys


def keys(first):
    steps = ("initial", "before", "file", "both", first, "resumed", "stable")
    rows = []
    count = 0
    for step in steps:
        n = int(step in ("initial", "before", "resumed", "stable"))
        rows.append(dict(event="key_" + step, active=True, closed=True,
                         before=[count] * 2 + [0] * 5, delta=[n] * 2 + [0] * 5,
                         after=[count + n] * 2 + [0] * 5))
        count += n
    for name in ("after_input", "ended"):
        rows.append(dict(event=name, host={"input": {"TARGET_F8_DOWN": 4, "TARGET_F8_UP": 4}}))
    return rows


class FocusTest(unittest.TestCase):
    def test_optional_evidence_cannot_disappear_or_change(self):
        from field_results import digest
        from vm_mac_focus import pinned_reader
        with tempfile.TemporaryDirectory() as root:
            batch = Path(root) / "batch"
            batch.mkdir()
            receipt = batch / "menu.jsonl"
            receipt.write_text("example")
            manifest = batch.parent / "EVIDENCE.sha256"
            manifest.write_text(digest(receipt) + "  batch/menu.jsonl\n")
            read = pinned_reader(batch, digest(manifest))
            self.assertEqual("example", read(receipt, optional=True))
            self.assertIsNone(read(batch / "other", optional=True))
            receipt.write_text("changed")
            with self.assertRaises(ValueError):
                read(receipt, optional=True)
            receipt.unlink()
            with self.assertRaises(ValueError):
                read(receipt, optional=True)

    def test_orders_are_distinct(self):
        for mode, first in (("renew-first", "renewed"), ("withdraw-first", "withdrawn")):
            with self.subTest(mode=mode):
                verify_keys(keys(first), mode)
                with self.assertRaises(ValueError):
                    verify_keys(keys("renewed" if first == "withdrawn" else "withdrawn"), mode)

    def test_no_click_or_key_leak(self):
        for i in (2, 3, 4):
            rows = keys("renewed")
            rows[i]["delta"][0] = 1
            with self.assertRaises(ValueError):
                verify_keys(rows, "renew-first")
        rows = keys("withdrawn") + [dict(event="canvas_resumed")]
        with self.assertRaises(ValueError):
            verify_keys(rows, "withdraw-first")

    def test_missing_or_duplicate_reset(self):
        for events in (["ended", "PASS"], ["ended", "reset", "reset", "PASS"],
                       ["ended", "PASS", "reset"]):
            with self.assertRaises(ValueError):
                ordered([dict(event=e) for e in events], ["ended", "reset", "PASS"])
