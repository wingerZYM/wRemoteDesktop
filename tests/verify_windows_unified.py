"""Exercise the single-EXE home screen with real sessions and a loopback broker."""
import argparse
import ctypes
from ctypes import wintypes as win
from contextlib import ExitStack
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from signaling_fixture import broker, post
from verify_apps import child_pids, click, enter, read_text, support_code, user, value, wait, window
from verify_host_disconnect import consent_window


def bounds(hwnd):
    rect = win.RECT()
    assert user.GetWindowRect(hwnd, ctypes.byref(rect))
    return rect.left, rect.top, rect.right, rect.bottom


def focused_button(dialog):
    class GuiThreadInfo(ctypes.Structure):
        _fields_ = [("size", win.DWORD), ("flags", win.DWORD),
                    ("active", win.HWND), ("focus", win.HWND), ("capture", win.HWND),
                    ("menu", win.HWND), ("move", win.HWND), ("caret", win.HWND),
                    ("caret_rect", win.RECT)]

    info = GuiThreadInfo()
    info.size = ctypes.sizeof(info)
    thread = user.GetWindowThreadProcessId(dialog, None)
    user.GetGUIThreadInfo.argtypes = [win.DWORD, ctypes.POINTER(GuiThreadInfo)]
    return info.focus if user.GetGUIThreadInfo(thread, ctypes.byref(info)) else None


def close(process):
    if process.poll() is None:
        hwnd = window(process)
        if hwnd:
            user.PostMessageW(hwnd, 0x0010, 0, 0)
        try:
            process.wait(timeout=12)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def check(binary, profile):
    for switches in (["--desktop-session"], ["--desktop-session", "--role=invalid"]):
        assert subprocess.run([binary, *switches], timeout=4).returncode == 2

    with ExitStack() as stack:
        def start():
            proc = subprocess.Popen([binary, f"--signaling-config={profile}"])
            stack.callback(close, proc)
            hwnd = wait(lambda: window(proc), "Missing home window")
            assert read_text(hwnd) == "wRemoteDesktop"
            assert not child_pids(proc.pid, binary.name)
            assert not user.IsWindowEnabled(user.GetDlgItem(hwnd, 2102))
            return proc, hwnd

        host, home = start()
        viewer, remote = start()
        original = bounds(home)
        assert value(remote, 2102) in ("连接对方", "Connect")
        assert all(user.IsWindowVisible(user.GetDlgItem(home, id_))
                   for id_ in (2114, 2115, 2116, 2131, 2141))
        click(home, 2131)
        host_window = wait(lambda: (w if (w := window(host)) and user.GetDlgItem(w, 2103) else None),
                           "Get help did not open the Host")
        code = wait(lambda: support_code(host_window), "No local code")
        assert bounds(host_window) == original, "Window jumped on switching to Get help"
        wait(lambda: value(host_window, 2143), "Missing expiry countdown")
        child, = child_pids(host.pid, binary.name)
        click(host_window, 2140)
        home = wait(lambda: (w if (w := window(host)) and user.GetDlgItem(w, 2131) else None),
                    "End waiting did not return to the home screen")
        assert not child_pids(host.pid, binary.name) and post(profile, "/assist/claim", code)[0] == 404
        click(home, 2131)
        host_window = wait(lambda: (w if (w := window(host)) and support_code(w) else None),
                           "Host did not publish the second code")
        fresh = support_code(host_window)
        assert fresh != code
        child, = child_pids(host.pid, binary.name)
        input_bounds = bounds(user.GetDlgItem(remote, 2101))
        enter(remote, "invalid")
        assert not user.IsWindowEnabled(user.GetDlgItem(remote, 2102))
        assert bounds(user.GetDlgItem(remote, 2101)) == input_bounds, "Editing moved the input"
        enter(remote, " ".join(fresh[i:i+4] for i in range(0, 12, 4)))
        click(remote, 2102)
        prompt = wait(lambda: consent_window(child), "Missing native local consent")
        view_child, = child_pids(viewer.pid, binary.name)
        assert child != view_child
        assert not user.IsWindowVisible(user.GetDlgItem(remote, 2131))
        wait(lambda: value(remote, 2139) in ("等待对方允许共享", "Waiting for approval"),
             "Viewer did not display the approval step")
        # TaskDialog's configured default is IDNO. Decline in this test.
        assert read_text(prompt) in ("远程协助 · 共享请求", "Remote Assistance · Sharing request")
        def cancel_has_focus():
            focused = focused_button(prompt)
            return focused and read_text(focused).replace("&", "") in ("取消", "Cancel")
        wait(cancel_has_focus, "Cancel did not receive initial focus", 4)
        user.PostMessageW(prompt, 0x0400 + 102, 7, 0)
        wait(lambda: value(remote, 2105) in ("对方已拒绝共享。", "The other person declined to share."),
             "Viewer did not observe refusal")
        wait(lambda: not child_pids(host.pid, binary.name) and not child_pids(viewer.pid, binary.name),
             "Session children did not exit")
        home = wait(lambda: (w if (w := window(host)) and user.GetDlgItem(w, 2131) else None),
                    "Host did not return home after refusal")
        assert user.IsWindowVisible(user.GetDlgItem(remote, 2131))
        assert not support_code(home) and post(profile, "/assist/claim", fresh)[0] == 404
        print("PASS idle home, role dispatch, end waiting, invalid input, native default decline, "
              "single-use codes, child cleanup and return to home")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True, help="Directory containing the unified client")
    parser.add_argument("--signaling-bin", type=Path, required=True)
    args = parser.parse_args()
    options = ("--listen-address=127.0.0.1", "--advertise-host=127.0.0.1")
    with TemporaryDirectory() as tmp, broker(args.signaling_bin.resolve(), Path(tmp), options=options) as profile:
        check(args.bin.resolve() / "wRemoteDesktop.exe", profile)
