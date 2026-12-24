"""Offline fixtures for the Windows VM matrix, including failure boundaries."""
import json
import tempfile
from pathlib import Path
import unittest

from verify_windows_vm_cases import verify
from windows_vm_cases import GROUPS, TASKS, read_rows, review, review_pair, valid_field


def observed(case):
    common = dict(action=case.action, ice="udp", exit=1, connected=1)
    h = dict(common, binary=case.client("host"), prompt=1, stop=1, revoked=1, oldInvalid=1)
    v = dict(common, binary=case.client("viewer"), frame=1, draws=[12, 9], accepted=1)
    if case.phase == "P1":
        v.update(sameWindow=1)
        if case.action == "cancel":
            for r in h, v:
                for key in ("connected", "frame", "draws", "accepted", "ice"):
                    r.pop(key, None)
            v.update(cancelled=1)
        else:
            h.update(accepted=1, muted=1, right=1, drag=1, shortcut=1, released=1, wheel=1)
            h.update(chat=1, offer=1, withdrawn=1, clean=1)
            v.update(activeZip=1, privatePreview=1, gestures=1, disconnect=1,
                     endedZip=1, newSnapshot=1, chat=1, sentFile=1, withdrawn=1)
    elif case.phase == "P2":
        for sender, receiver in (("host", v), ("viewer", h)):
            receiver.update(copy=1, chat=1, files=int(case.files),
                            clip="received" if case.permits(sender) else "unchanged")
        if case.files:
            h.update(unread=int(case.new_role == "host"), offer=1, withdrawn=1, clean=1, returned=1)
            v.update(sentFile=1, withdrawn=1, returned=1)
    else:
        h.update(promptMs=1800000, enableMs=2000 if case.baseline == 159 else 0,
                 received=[1, 0, 0], offer=1, clean=1)
        v.update(sent=["baseline", "file", "overlap"], sentFile=1)
        if case.action == "renew":
            h.update(renewed=1, withdrawn=1, lateInput=0, recheckKeys=1)
            v.update(withdrawn=1, recheckFocus=1)
            v["sent"].extend(["file" if case.baseline == 159 else "reminder", "resumed"])
            h["received"].extend([0, 1])
        else:
            h.pop("stop")
            h.update(expired=1, expiryMs=300000)
            v.update(expired=1)
            v["sent"].append("grace")
            h["received"].append(0)
        h["chatActive"] = [0] * len(v["sent"])
        v["focused"] = [1] * len(v["sent"])
        for row in h, v:
            row["resources"] = [[1 + n * 300, 64000, 123]
                                for n in range(7 if case.action == "renew" else 8)]
    return h, v


class WindowsVmTests(unittest.TestCase):
    def test_fixed_scope(self):
        self.assertCountEqual(GROUPS["all"], TASKS)
        self.assertEqual(GROUPS["all"], GROUPS["short"] + GROUPS["long"])
        matrix = {(c.baseline, c.new_role, c.action)
                  for task in GROUPS["p2"] for c in TASKS[task]}
        self.assertEqual(len(matrix), 12)
        for baseline, previous in ((159, "send"), (138, "receive")):
            for side in ("host", "viewer"):
                self.assertEqual({m for b, r, m in matrix if b == baseline and r == side},
                                 {"both", "off", "send", "receive"} - {previous})
        for task in GROUPS["short"]:
            self.assertEqual({c.limit for c in TASKS[task]}, {300})
        for task in GROUPS["long"]:
            case, = TASKS[task]
            self.assertTrue(1800 < case.limit < 2400)

    def test_roles(self):
        for task in GROUPS["p2"]:
            for case in TASKS[task]:
                self.assertEqual(case.client(case.new_role), "n" + str(case.baseline))
                self.assertEqual(case.permits(case.new_role), case.action in ("both", "send"))
                self.assertEqual(case.permits("viewer" if case.new_role == "host" else "host"),
                                 case.action in ("both", "receive"))

    def test_pairs(self):
        for task, cases in TASKS.items():
            h, v = [], []
            for index, case in enumerate(cases, 1):
                x, y = observed(case)
                h.append(dict(x, case=index))
                v.append(dict(y, case=index))
            for row in h, v:
                row.append(dict(restored=1, source="assisted"))
            self.assertEqual(review_pair(task, h, v), [[] for c in cases])
            with self.assertRaises(ValueError):
                review_pair(task, h[:-1], v)
            with self.assertRaises(ValueError):
                review_pair(task, h, [dict(v[0], case=0), *v[1:]])

    def rejects(self, task, index, side, **changes):
        case = TASKS[task][index]
        rows = observed(case)
        rows[side].update(changes)
        self.assertTrue(review(case, *rows), (case, changes))

    def test_signed_wheel_delivery(self):
        case = TASKS["U"][1]
        host, viewer = observed(case)
        samples = [[a, d] for a in ("v", "h") for d in (120, -120, 60, -60)]
        viewer["wheelSamples"] = samples
        self.assertIn("wheel-sequence", review(case, host, viewer))
        for actual in (samples[:-1], samples[::-1], samples + [["v", 0]],
                       samples[:4] * 2):
            host["wheelSamples"] = actual
            self.assertIn("wheel-sequence", review(case, host, viewer))
        host["wheelSamples"] = samples
        self.assertFalse(review(case, host, viewer))
        self.assertTrue(valid_field("wheelSamples", samples))
        for bad in ([["x", 120]], [["v", True]], [["h", 32768]], samples * 3):
            self.assertFalse(valid_field("wheelSamples", bad))

    def test_file_input_pause_and_recovery(self):
        case = TASKS["V"][1]
        host, viewer = observed(case)
        viewer["fileProbes"] = [1] * 5
        for actual in ([1] * 5, [0, 0, 1, 1, 1], [0, 1, 1, 1]):
            host["fileProbes"] = actual
            self.assertIn("file-input", review(case, host, viewer))
        host["fileProbes"] = [0, 1, 1, 1, 1]
        self.assertFalse(review(case, host, viewer))

    def test_input_before_closing_both_panels(self):
        case, = TASKS["I"]
        host, viewer = observed(case)
        viewer["panelProbes"] = [1, 1]
        for result in (None, [0, 1], [1, 2], [1, 0]):
            host["panelProbes"] = result
            self.assertIn("panel-recovery", review(case, host, viewer))
        host["panelProbes"] = [1, 1]
        self.assertFalse(review(case, host, viewer))
        host["received"][-1] = 0
        self.assertIn("input", review(case, host, viewer))

    def test_launcher(self):
        self.rejects("U", 0, 1, frame=1)
        self.rejects("V", 0, 0, ice="udp")
        self.rejects("V", 2, 1, withdrawn=0)
        self.rejects("U", 2, 0, clean=0)
        self.rejects("U", 1, 1, frame=0)
        self.rejects("U", 1, 1, draws=[8, 0])
        self.rejects("V", 1, 0, wheel=0)
        self.rejects("V", 1, 0, released=0)
        self.rejects("U", 1, 1, endedZip=0)
        self.rejects("U", 2, 1, newSnapshot=0)
        self.rejects("V", 2, 1, sameWindow=0)
        self.rejects("V", 2, 0, oldInvalid=0)

    def test_privacy(self):
        self.rejects("A", 0, 1, clip="received")
        self.rejects("C", 0, 0, clip="received")
        self.rejects("D", 1, 1, files=1)
        self.rejects("A", 2, 0, unread=0)
        self.rejects("B", 2, 0, unread=1)
        self.rejects("B", 2, 0, offer=0)
        self.rejects("B", 2, 0, withdrawn=0)
        self.rejects("A", 2, 1, returned=0)
        self.rejects("C", 2, 0, clean=0)

    def test_endurance(self):
        self.rejects("E", 0, 0, received=[1, 0, 0, 1, 1])
        self.rejects("I", 0, 0, received=[1, 0, 0, 0, 0])
        self.rejects("E", 0, 0, enableMs=0)
        self.rejects("I", 0, 0, enableMs=2000)
        self.rejects("E", 0, 1, sent=["baseline", "file", "overlap", "reminder", "resumed"])
        self.rejects("K", 0, 0, expiryMs=220000)
        self.rejects("G", 0, 0, promptMs=900000)
        self.rejects("G", 0, 1, resources=[[1, 10, 10]])
        self.rejects("K", 0, 1, expired=0)
        self.rejects("K", 0, 0, stop=1)
        self.rejects("G", 0, 1, withdrawn=1)

    def test_missing_evidence(self):
        case = TASKS["E"][0]
        host, viewer = observed(case)
        del viewer["focused"], host["chatActive"]
        self.assertEqual(review(case, host, viewer), ["canvas-focus", "chat-focus"])
        host, viewer = observed(case)
        viewer["resources"][2][0] += 60
        self.assertEqual(review(case, host, viewer), ["viewer.resources"])

    def test_focus_control(self):
        case = TASKS["E"][0]
        host, viewer = observed(case)
        self.assertEqual(review(case, host, viewer), [])
        viewer["focused"][1] = 0
        self.assertIn("canvas-focus", review(case, host, viewer))
        host["chatActive"][4] = 1
        self.assertIn("chat-focus", review(case, host, viewer))
        host["recheckKeys"] = 0
        self.assertIn("confirmed-recovery", review(case, host, viewer))

    def test_cli_pair(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = [Path(tmp) / role for role in ("host", "viewer")]
            for task, cases in TASKS.items():
                for side, path in enumerate(paths):
                    rows = [dict(observed(case)[side], case=index)
                            for index, case in enumerate(cases, 1)]
                    rows.append(dict(restored=1, source="assisted"))
                    path.write_text("".join(json.dumps(row) + "\n" for row in rows))
                self.assertTrue(verify(task, *paths)["passed"])
                if task in ("U", "V", "E", "I"):
                    self.assertFalse(verify(task, *paths, input_regression=True)["passed"])
                else:
                    with self.assertRaises(ValueError):
                        verify(task, *paths, input_regression=True)

    def test_reject_invalid_report(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "data"
            for line in ('{"case":0,"case":1}', '{"case":false}', '{"other":"arbitrary"}', '{"text":"hello world"}',
                         '{"value":"000000000000"}', '{"draws":[-1,2]}'):
                path.write_text(line + "\n")
                with self.assertRaises(ValueError):
                    read_rows(path)


if __name__ == "__main__":
    unittest.main()
