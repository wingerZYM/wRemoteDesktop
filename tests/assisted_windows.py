"""Authorized settings and diagnostic checks on a new, non-input Windows desktop."""
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import subprocess
import time
import uuid
import zipfile

from assisted import Refused, WINDOWS_TASKS, digest, main, require
from verify_support_windows import callback, cls, u, windows


PROGRAMS = {"client": "wRemoteDesktop.exe", "fixture": "win_settings_test.exe"}
k = c.WinDLL("kernel32", use_last_error=True)


class Startup(c.Structure):
    _fields_ = [("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR),
                ("title", w.LPWSTR), ("options", w.DWORD * 8), ("show", w.WORD),
                ("size", w.WORD), ("data", c.c_void_p), ("handles", w.HANDLE * 3)]


class Process(c.Structure):
    _fields_ = [("handle", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]


def bind(lib, name, result, *args):
    func = getattr(lib, name)
    func.argtypes, func.restype = args, result
    return func


create = bind(u, "CreateDesktopW", w.HANDLE, w.LPCWSTR, c.c_void_p, c.c_void_p,
              w.DWORD, w.DWORD, c.c_void_p)
thread_desktop = bind(u, "GetThreadDesktop", w.HANDLE, w.DWORD)
set_desktop = bind(u, "SetThreadDesktop", w.BOOL, w.HANDLE)
input_desktop = bind(u, "OpenInputDesktop", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
close_desktop = bind(u, "CloseDesktop", w.BOOL, w.HANDLE)
info = bind(u, "GetUserObjectInformationW", w.BOOL, w.HANDLE, c.c_int, c.c_void_p,
            w.DWORD, c.POINTER(w.DWORD))
launch = bind(k, "CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, c.c_void_p, c.c_void_p,
              w.BOOL, w.DWORD, c.c_void_p, w.LPCWSTR, c.POINTER(Startup), c.POINTER(Process))
close = bind(k, "CloseHandle", w.BOOL, w.HANDLE)
exit_code = bind(k, "GetExitCodeProcess", w.BOOL, w.HANDLE, c.POINTER(w.DWORD))
image_name = bind(k, "QueryFullProcessImageNameW", w.BOOL, w.HANDLE, w.DWORD,
                  w.LPWSTR, c.POINTER(w.DWORD))
times = bind(k, "GetProcessTimes", w.BOOL, w.HANDLE, *([c.POINTER(c.c_ulonglong)] * 4))
terminate = bind(k, "TerminateProcess", w.BOOL, w.HANDLE, w.UINT)
wait_process = bind(k, "WaitForSingleObject", w.DWORD, w.HANDLE, w.DWORD)
owner = bind(u, "GetWindow", w.HWND, w.HWND, w.UINT)
ancestor = bind(u, "GetAncestor", w.HWND, w.HWND, w.UINT)
enumerate_desktop = bind(u, "EnumDesktopWindows", w.BOOL, w.HANDLE, callback, w.LPARAM)
enabled = bind(u, "IsWindowEnabled", w.BOOL, w.HWND)
send = bind(u, "SendMessageTimeoutW", w.LPARAM, w.HWND, w.UINT, w.WPARAM, w.LPARAM,
            w.UINT, w.UINT, c.POINTER(w.LPARAM))


def desktop_name(handle):
    buf = c.create_unicode_buffer(256)
    require(handle and info(handle, 2, buf, c.sizeof(buf), None), "desktop-unavailable")
    return buf.value


def foreground():
    handle = input_desktop(0, False, 1)
    require(handle, "input-desktop-unavailable")
    try:
        return desktop_name(handle)
    finally:
        close_desktop(handle)


@contextmanager
def private_desktop():
    name = "wRDQA" + uuid.uuid4().hex
    original = thread_desktop(k.GetCurrentThreadId())
    active = foreground()
    desk = create(name, None, None, 0, 0x01ff, None)
    require(desk, "desktop-create")
    try:
        # Only this controller thread joins the new desktop. Never switch user input.
        require(set_desktop(desk), "desktop-join")

        def check():
            require(desktop_name(thread_desktop(k.GetCurrentThreadId())) == name
                    and foreground() == active != name, "desktop-changed")

        check()
        yield name, check, desk
    finally:
        require(set_desktop(original) and close_desktop(desk), "desktop-close")


def identity(proc):
    started, finished, kernel, user = (c.c_ulonglong() for _ in range(4))
    path, length = c.create_unicode_buffer(32768), w.DWORD(32768)
    require(wait_process(proc.handle, 0) == 258
            and times(proc.handle, started, finished, kernel, user)
            and image_name(proc.handle, 0, path, length), "process-changed")
    return proc.pid, started.value, Path(path.value)


@contextmanager
def running(run, desktop, role):
    name, check, _ = desktop
    path = run.paths[role]
    args = [str(path)]
    if role == "client":
        args.append("--signaling-server=127.0.0.1:9")
    run.check()
    check()
    require(digest(path) == run.hashes[role], "binary-changed")
    startup, proc = Startup(), Process()
    startup.cb = c.sizeof(startup)
    startup.desktop = "WinSta0\\" + name
    command = c.create_unicode_buffer(subprocess.list2cmdline(args))
    require(launch(str(path), command, None, None, False, 0x08000000, None,
                   str(path.parent), startup, proc), "launch")
    close(proc.thread)
    try:
        yield proc
        until = time.monotonic() + 30
        while wait_process(proc.handle, 100) == 258:
            run.check()
            check()
            require(time.monotonic() < until, "exit-timeout")
        status = w.DWORD()
        require(exit_code(proc.handle, status) and status.value == 0, "bad-exit")
    finally:
        if wait_process(proc.handle, 0) == 258:
            terminate(proc.handle, 1)
        stopped = wait_process(proc.handle, 5000) == 0
        close(proc.handle)
        require(stopped, "process-cleanup")


class UI:
    def __init__(self, run, desktop, proc):
        self.run, self.desktop, self.proc = run, desktop, proc
        self.expected = identity(proc)
        require(self.expected[2] == run.paths["client"], "wrong-image")

    def check(self, hwnd=None):
        self.run.check()
        self.desktop[1]()
        require(identity(self.proc) == self.expected, "process-changed")
        if hwnd is not None:
            pid = w.DWORD()
            tid = u.GetWindowThreadProcessId(hwnd, c.byref(pid))
            roots = []

            @callback
            def collect(window, unused):
                roots.append(window)
                return True

            require(tid and pid.value == self.proc.pid, "wrong-process")
            require(enumerate_desktop(self.desktop[2], collect, 0) and ancestor(hwnd, 2) in roots,
                    "wrong-desktop")
            require(u.IsWindowVisible(hwnd) and enabled(hwnd), "inactive-control")

    def wait(self, predicate):
        end = time.monotonic() + 20
        while time.monotonic() < end:
            self.check()
            result = predicate()
            if result:
                return result
            time.sleep(.05)
        require(False, "ui-timeout")

    def dialog(self, kind, marker, skip=None):
        def find():
            found = [hwnd for hwnd in windows(self.proc.pid, kind)
                     if hwnd != skip and u.GetDlgItem(hwnd, marker)]
            require(len(found) <= 1, "ambiguous-window")
            return found[0] if found else None
        hwnd = self.wait(find)
        self.check(hwnd)
        return hwnd

    def message(self, hwnd, msg, wp=0, lp=0):
        self.check(hwnd)
        result = w.LPARAM()
        require(send(hwnd, msg, wp, lp, 2, 2000, result), "ui-unresponsive")
        return result.value

    def read(self, hwnd):
        buf = c.create_unicode_buffer(self.message(hwnd, 14) + 1)
        self.message(hwnd, 13, len(buf), c.addressof(buf))
        return buf.value

    def command(self, window, action, *, menu=False):
        child = 0 if menu else u.GetDlgItem(window, action)
        if not menu:
            require(child and cls(child) == "Button", "wrong-button")
            self.check(child)
        self.check(window)
        require(u.PostMessageW(window, 0x111, action, child), "command-failed")

    def draft(self, home):
        def open_page():
            self.command(home, 806, menu=True)
            dialog = self.dialog("#32770", 3010)
            combo = u.GetDlgItem(dialog, 3051)
            require(combo and cls(combo) == "ComboBox" and self.message(combo, 0x146) == 3,
                    "wrong-settings-page")
            return dialog, combo

        def cancel(dialog):
            self.command(dialog, 2)
            self.wait(lambda: dialog not in windows(self.proc.pid, "#32770"))

        window, combo = open_page()
        before = self.message(combo, 0x147)
        require(before in range(3), "unexpected-reminder")
        changed = (before + 1) % 3
        require(self.message(combo, 0x14e, changed) == changed, "draft-failed")
        self.message(window, 0x111, 3051 | (1 << 16), combo)
        require(enabled(u.GetDlgItem(window, 1)) and self.message(combo, 0x147) == changed,
                "unchanged-draft")
        cancel(window)
        window, combo = open_page()
        require(self.message(combo, 0x147) == before, "draft-persisted")
        cancel(window)

    def diagnostics(self, home, dest):
        self.command(home, 801, menu=True)
        diag = self.dialog("wRD.Support", 20)
        self.command(diag, 32)
        preview = self.wait(lambda: u.IsWindowVisible(u.GetDlgItem(diag, 10))
                            and self.read(u.GetDlgItem(diag, 10)))
        self.command(diag, 12)
        picker = self.dialog("#32770", 1, home)
        require(owner(picker, 4) == diag and not dest.exists(), "wrong-picker")

        def filename():
            edits = []

            @callback
            def find(control, unused):
                if (cls(control) == "Edit" and cls(u.GetParent(control)) == "ComboBox"
                        and u.IsWindowVisible(control)):
                    edits.append(control)
                return True

            u.EnumChildWindows(picker, find, 0)
            require(len(edits) <= 1, "ambiguous-edit")
            return edits[0] if edits else None

        edit = self.wait(filename)
        value = c.create_unicode_buffer(str(dest))
        require(self.message(edit, 12, 0, c.addressof(value)) and self.read(edit) == str(dest)
                and owner(picker, 4) == diag and not dest.exists(), "destination-changed")
        self.command(picker, 1)
        self.wait(lambda: dest.is_file() and zipfile.is_zipfile(dest))
        with zipfile.ZipFile(dest) as archive:
            allowed = {"manifest.json", "system.json", "session.json", "events.jsonl", "video_samples.jsonl", "performance.jsonl"}
            names = archive.namelist()
            require(len(set(names)) == len(names) and set(names) <= allowed
                    and json.loads(archive.read("manifest.json"))["contains_raw_logs"] is False
                    and all(archive.read(n).decode() in preview.replace("\r\n", "\n") for n in names),
                    "preview-mismatch")


def guards(run, desktop):
    """Exercise the same target checks without sending anything to a decoy."""
    def refuse(action, expected):
        try:
            action()
        except Refused as exc:
            require(str(exc) == expected, "unexpected-refusal")
            run.log("refused", reason=expected)
            return
        require(False, "guard-missed")

    run.step = "decoy"
    with running(run, desktop, "client") as first:
        ui = UI(run, desktop, first)
        home = ui.dialog("#32770", 2114)
        with running(run, desktop, "client") as other:
            decoy = UI(run, desktop, other)
            second = decoy.dialog("#32770", 2114)
            refuse(lambda: ui.check(second), "wrong-process")
            decoy.command(second, 806, menu=True)
            settings = decoy.dialog("#32770", 3010)
            run.step = "disabled"
            refuse(lambda: decoy.check(u.GetDlgItem(settings, 1)), "inactive-control")
            decoy.command(settings, 2)
            decoy.wait(lambda: settings not in windows(other.pid, "#32770"))
            decoy.check(second)
            require(u.PostMessageW(second, 0x10, 0, 0), "close-failed")
        run.step = "exited"
        refuse(decoy.check, "process-changed")
        ui.check(home)
        require(u.PostMessageW(home, 0x10, 0, 0), "close-failed")


def exercise(run, root):
    # The fixture uses ScopedTempDir. Keep it under this run even on cancellation.
    os.environ.update(TEMP=str(root), TMP=str(root))
    with private_desktop() as desktop:
        if run.task == "windows-guards":
            guards(run, desktop)
            return
        run.step = "temporary-profile-save"
        with running(run, desktop, "fixture"):
            pass
        run.log("verified")
        run.step = "launcher"
        with running(run, desktop, "client") as proc:
            ui = UI(run, desktop, proc)
            home = ui.dialog("#32770", 2114)
            run.step = "discard-and-reopen"
            ui.draft(home)
            run.log("verified")
            run.step = "diagnostics"
            ui.diagnostics(home, root / "diagnostics.zip")
            run.log("verified")
            run.step = "exit"
            ui.check(home)
            require(u.PostMessageW(home, 0x10, 0, 0), "close-failed")
    run.log("reaped")


if __name__ == "__main__":
    main(exercise, WINDOWS_TASKS, PROGRAMS)
