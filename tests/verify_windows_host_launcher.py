"""Run a release Host against a private loopback broker on a Windows desktop."""
import argparse
from contextlib import ExitStack
from ctypes import wintypes
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import time

from signaling_fixture import windows_client, broker, post
from verify_apps import callback, child_pids, click, enter, support_code, user, value, video_window, wait
from verify_host_disconnect import consent_window
from verify_viewer_status import launcher
from verify_windows_viewer_disconnect import owner


def sharing_bar(pid):
    found = []
    @callback
    def visit(hwnd, unused):
        if owner(hwnd) == pid and user.IsWindowVisible(hwnd) and user.GetDlgItem(hwnd, 1001):
            if value(hwnd, 1001) in ("停止共享", "Stop sharing"):
                found.append(hwnd)
        return True
    user.EnumWindows(visit, 0)
    return next(iter(found), None)


def check_chat_failure(executable, profile):
    env = dict(os.environ, WRD_TEST_HOST_CHAT_FAILURE="1")
    with launcher(executable, profile, role="host", env=env) as host:
        wait(lambda: value(host, 2105) in ("会话未能建立，请重新生成协助码。", "Could not connect. Get a new code."),
             "Host did not report the test failure")
        assert value(host, 2108) in ("会话沟通", "Chat"), "Stale unread badge"
        assert not user.IsWindowEnabled(user.GetDlgItem(host, 2108))
        assert child_pids(owner(host), executable.name), "Session exited before checking the badge"
        print("PASS Host failure clears the unread badge before the child exits", flush=True)


def startup_timeout(executable, profile):
    with launcher(executable, profile, role="host") as host:
        start = time.monotonic()
        assert value(host, 2105) in ("正在获取协助码…", "Getting a code…")
        pid = owner(host)
        child, = wait(lambda: child_pids(pid, executable.name), "Test child did not start")
        wait(lambda: value(host, 2105) in ("正在停止协助…", "Stopping assistance…"),
             "Host missed the startup deadline", 70)
        stopping = time.monotonic()
        assert 55 < stopping - start < 68
        wait(lambda: child not in child_pids(pid, executable.name), "Job did not close", 15)
        shutdown = time.monotonic() - stopping
        assert 6 < shutdown < 13
        wait(lambda: user.IsWindowEnabled(user.GetDlgItem(host, 2103)),
             "Host did not allow another attempt")
        assert not support_code(host)
        print(f"PASS startup timed out after {stopping - start:.1f}s; "
              f"unresponsive child exited after another {shutdown:.1f}s")


def verify(folder, profile, mode):
    with ExitStack() as stack:
        host_bin = windows_client(folder, "host")
        host = stack.enter_context(launcher(host_bin, profile, role="host"))
        first = wait(lambda: support_code(host), "Host did not publish its initial code")

        def replaced(old, seconds=35):
            new = wait(lambda: s if (s := support_code(host)) and s != old else None,
                       "Host did not replace the code", seconds)
            assert post(profile, "/assist/claim", old)[0] == 404
            return new

        if mode == "expiry":
            before = time.monotonic()
            replaced(first, 325)
            elapsed = time.monotonic() - before
            assert 295 < elapsed < 325, elapsed
            print(f"PASS code expired and renewed automatically after {elapsed:.1f}s")
            return

        click(host, 2103)
        second = replaced(first)
        print("PASS initial code, manual renewal and old lease revoked", flush=True)
        viewer = stack.enter_context(launcher(windows_client(folder, "viewer"), profile))
        enter(viewer, second)
        click(viewer, 2102)
        wait(lambda: value(viewer, 2105) in ("等待对方确认共享。", "Waiting for the other person to allow sharing."),
             "Viewer did not reach the consent dialog")
        pid, = child_pids(owner(host), host_bin.name)
        wait(lambda: consent_window(pid), "Missing native consent window")
        wait(lambda: not value(host, 2101) and not user.IsWindowEnabled(user.GetDlgItem(host, 2103)),
             "Host did not clear the claimed code and disable renewal")
        if mode == "share":
            print("SHARE_NOW", flush=True)
            def frame():
                text = value(viewer, 2105)
                if text.startswith(("已显示远程桌面 ", "Remote desktop displayed at ")):
                    return text
                if value(viewer, 2102) in ("连接", "连接对方", "Connect"):
                    raise RuntimeError(text)
            first_frame = wait(frame, "Missing first frame", 80)
            wait(lambda: video_window(owner(viewer)), "Missing Viewer video window")
            wait(lambda: sharing_bar(pid), "Missing Host sharing bar")
            print("STOP_NOW", first_frame, flush=True)
        else:
            click(viewer, 2102)
        replaced(second, 180 if mode == "share" else 35)
        wait(lambda: pid not in child_pids(owner(host), host_bin.name), "Old child still running")
        wait(lambda: value(viewer, 2102) in ("连接", "连接对方", "Connect"), "Viewer did not disconnect")
        print("PASS session ended, original Host window renewed automatically and old code was revoked",
              flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--mode", choices=("withdraw", "share", "expiry"), default="withdraw")
    parser.add_argument("--startup-fixture", type=Path,
                        help="also check real startup and shutdown deadlines with a stalled test child")
    args = parser.parse_args()
    user.IsWindowVisible.argtypes = [wintypes.HWND]
    folder = args.bin.resolve()
    with TemporaryDirectory() as temp, broker(folder, Path(temp), options=(
            "--listen-address=127.0.0.1", "--advertise-host=127.0.0.1")) as profile:
        if args.startup_fixture:
            fixture = args.startup_fixture.resolve(strict=True)
            check_chat_failure(fixture, profile)
            startup_timeout(fixture, profile)
        verify(folder, profile, args.mode)
