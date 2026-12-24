"""Exercise only our own synthetic dialogs on a private, non-input desktop."""
import ctypes as c
from ctypes import wintypes as w
import os
import subprocess
import sys
from uuid import uuid4
from types import SimpleNamespace
import time
import unittest
from unittest.mock import Mock, patch

from assisted import Refused
from assisted_pair_ready import BUTTON, CANCEL, LocalUI, choose
from assisted_windows import (callback, close_desktop, create, desktop_name, enumerate_desktop,
                              foreground, k, set_desktop, thread_desktop, u)
from verify_support_windows import cls, text


class DialogTest(unittest.TestCase):
    def exercise(self, desk, name, active, role, abort):
        plan = SimpleNamespace(sha256="a"*64, data={
            "batch": "b"*32, "end": "2000-01-01T00:00:00Z",
            "host": {"ip": "192.168.77.11"}, "viewer": {"ip": "192.168.77.12"}})

        def check():
            self.assertEqual(desktop_name(thread_desktop(k.GetCurrentThreadId())), name)
            self.assertEqual(foreground(), active)
            self.assertNotEqual(name, active)

        def dialogs():
            result = []

            @callback
            def visit(hwnd, unused):
                pid = w.DWORD()
                u.GetWindowThreadProcessId(hwnd, c.byref(pid))
                if pid.value == os.getpid() and cls(hwnd) == "#32770" and u.IsWindowVisible(hwnd):
                    result.append(hwnd)
                return True

            # EnumDesktopWindows can return zero when the desktop is empty.
            enumerate_desktop(desk, visit, 0)
            return result

        seen = []
        limit = time.monotonic() + 15

        def guard():
            check()
            self.assertLess(time.monotonic(), limit)
            found = dialogs()
            if not found or seen:
                return
            window, = found
            seen.append(window)
            self.assertEqual(u.SendMessageW(window, 0x400, 0, 0) & 0xffff, CANCEL)
            self.assertEqual(text(u.GetDlgItem(window, CANCEL)), "取消")
            self.assertIn("自动传码", text(u.GetDlgItem(window, 100)))
            self.assertEqual(text(u.GetDlgItem(window, BUTTON[role])), "仅本轮授权 " + role.title())
            self.assertIn(plan.data["batch"], text(u.GetDlgItem(window, 100)))
            if abort == "lock":
                raise Refused("desktop-changed")
            if abort == "close":
                self.assertTrue(u.PostMessageW(window, 0x10, 0, 0))
            else:
                self.assertTrue(u.PostMessageW(window, 0x100, abort, 0))

        if abort == "lock":
            with self.assertRaisesRegex(Refused, "desktop-changed"):
                choose(role, plan, guard)
        else:
            self.assertEqual(choose(role, plan, guard), "cancel")

        self.assertEqual(len(seen), 1)
        self.assertFalse(u.IsWindow(w.HWND(seen[0])))
        self.assertEqual(dialogs(), [])
        self.assertEqual(foreground(), active)

    def test_private_desktop(self):
        name = "wRDDialog" + uuid4().hex
        active = foreground()
        desk = create(name, None, None, 0, 0x01ff, None)
        self.assertTrue(desk)
        try:
            # Exit the GUI process (including IME threads) before checking cleanup.
            subprocess.run([sys.executable, "-B", "-W", "error", __file__, name],
                           timeout=35, check=True)
            self.assertEqual(foreground(), active)
        finally:
            self.assertTrue(close_desktop(desk))

    def test_only_raise_the_verified_card(self):
        ui = LocalUI("viewer")
        ui.card = 42
        ui.parent = (5, 1, "pilot")
        ui.server = (6, 1, "server")

        def owner(window, pid):
            pid._obj.value = 5
            return 1

        with patch("assisted_pair_win.bind") as bind, patch("assisted_pair_win.u") as user, \
                patch("verify_support_windows.cls", return_value="Static"), \
                patch("assisted_pair_ready.process_image", side_effect=[ui.parent, ui.server]*2):
            user.GetWindowThreadProcessId.return_value = 0
            with self.assertRaisesRegex(Refused, "changed-test-card"):
                ui.present_card()
            bind.assert_not_called()
            user.GetWindowThreadProcessId.side_effect = owner
            user.IsIconic.return_value = False
            ui.present_card()
            bind.return_value.assert_called_once_with(42, None, 0, 0, 0, 0, 0x13)
            user.ShowWindow.assert_not_called()


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1].startswith("wRDDialog"):
        name = sys.argv[1]
        active = foreground()
        case = DialogTest()
        case.assertNotEqual(name, active)
        u.OpenDesktopW.restype = w.HANDLE
        desk = u.OpenDesktopW(name, 0, False, 0x01ff)
        case.assertTrue(desk and set_desktop(desk))
        for role, abort in (("host", 13), ("viewer", 27), ("host", "close"),
                            ("viewer", "lock")):
            case.exercise(desk, name, active, role, abort)
    else:
        unittest.main()
