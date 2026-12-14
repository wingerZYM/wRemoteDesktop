"""Observe the status control of a real Windows Viewer from invitation to exit."""
import argparse
from contextlib import contextmanager, ExitStack
from ctypes import byref, wintypes
from pathlib import Path
import queue
import subprocess
import tempfile
import threading
import time

from mac_app_fixture import staged_mac_app
from signaling_fixture import broker
from verify_apps import child_pids, click, enter, support_code, user, value, wait, window
from verify_host_disconnect import consent_window
from verify_mac_host import wait_ready


@contextmanager
def launcher(exe, profile, *, role="viewer", env=None):
    proc = subprocess.Popen([exe, "--role=" + role, "--signaling-config=" + str(profile)], env=env)
    try:
        hwnd = wait(lambda: window(proc), "Launcher did not open")
        yield hwnd
    finally:
        if proc.poll() is None:
            hwnd = window(proc)
            if hwnd:
                user.PostMessageW(hwnd, 0x0010, 0, 0)
            try:
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)


def observe(hwnd, expected, timeout):
    deadline = time.monotonic() + timeout
    seen = []
    while time.monotonic() < deadline:
        text = value(hwnd, 2105)
        if text and (not seen or seen[-1] != text):
            print("Viewer |", text, flush=True)
            seen.append(text)
        if any(text.startswith(failure) for failure in ("对方已拒绝共享", "对方未在规定时间内确认共享",
                                                        "对方没有可共享的桌面", "未能建立连接")) and not text.startswith(expected[-1]):
            break
        if text.startswith(expected[-1]):
            index = 0
            for label in seen:
                if label.startswith(expected[index]):
                    index += 1
                    if index == len(expected):
                        return
            break
        time.sleep(.005)
    raise RuntimeError(f"Expected ordered Viewer labels {expected}, observed {seen}")


def verify(args):
    with ExitStack() as stack:
        state = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        options = ("--listen-address=" + args.address, "--advertise-host=" + args.address) if args.package else ()
        profile = stack.enter_context(broker(args.signaling_bin, state, options=options))
        if args.package:
            command, binary = stack.enter_context(staged_mac_app(args))
            subprocess.run(command("cat > signaling.conf"), input=profile.read_bytes(), check=True)
            host = subprocess.Popen(command("exec " + binary + " --desktop-session --role=host"), stdin=subprocess.PIPE,
                                    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            def stop():
                host.stdin.close()
                try:
                    host.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    host.kill()
                    host.wait(timeout=5)
            stack.callback(stop)
            events = queue.Queue()
            def read():
                for line in host.stdout:
                    status = line.decode("ascii").strip()
                    if status in {"CONNECTING", "CONSENT_REQUIRED", "CONSENT_DECLINED",
                                  "NO_DESKTOP", "PERMISSIONS_REQUIRED", "DISCONNECTED", "REVOKED"}:
                        print("Mac Host |", status, flush=True)
                    events.put(status)
                events.put(None)
            threading.Thread(target=read, daemon=True).start()
            code = wait_ready(host, events)
        else:
            local = stack.enter_context(launcher(args.host, profile, role="host"))
            code = wait(lambda: support_code(local), "Windows Host did not publish a code")
        viewer = stack.enter_context(launcher(args.viewer, profile))
        enter(viewer, code)
        click(viewer, 2102)
        if args.package:
            observe(viewer, ["对方没有可共享的桌面。"], 45)
            wait(lambda: user.IsWindowEnabled(user.GetDlgItem(viewer, 2102)), "Viewer did not return to idle")
            assert value(viewer, 2105) == "对方没有可共享的桌面。"
        else:
            observe(viewer, ["等待对方确认共享。"], 35)
            if args.decline:
                pid = wintypes.DWORD()
                user.GetWindowThreadProcessId(local, byref(pid))
                def prompt():
                    return next((w for child in child_pids(pid.value, args.host.name)
                                 if (w := consent_window(child))), None)
                dialog = wait(prompt, "Missing native Windows confirmation")
                if not user.PostMessageW(dialog, 0x0400 + 102, 7, 0):
                    raise RuntimeError("Failed to decline the native confirmation")
                observe(viewer, ["对方已拒绝共享。"], 15)
            elif args.timeout:
                observe(viewer, ["对方未在规定时间内确认共享"], 75)
            else:
                print("CONSENT_REQUIRED | 请在 Windows Host 点共享", flush=True)
                observe(viewer, ["已连接，等待首帧。", "已显示远程桌面 "], 90)
        print("PASS Windows Viewer status", flush=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    hosts = p.add_mutually_exclusive_group(required=True)
    hosts.add_argument("--host", type=Path, help="Windows Host executable")
    hosts.add_argument("--package", type=Path, help="signed Mac package for a headless Mac")
    p.add_argument("--signaling-bin", required=True, type=Path)
    p.add_argument("--viewer", required=True, type=Path)
    p.add_argument("--mac", help="Mac SSH hostname or alias")
    p.add_argument("--address", help="Windows address reachable from the Mac")
    p.add_argument("--wsl-distro")
    negative = p.add_mutually_exclusive_group()
    negative.add_argument("--decline", action="store_true", help="decline the Windows confirmation")
    negative.add_argument("--timeout", action="store_true", help="leave Windows consent unanswered")
    args = p.parse_args()
    if args.package and (not args.address or not args.mac or args.timeout or args.decline):
        p.error("The headless Mac test requires --mac and --address and does not use --timeout or --decline")
    verify(args)
