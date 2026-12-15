"""Verify GTK Viewer gestures against a Windows desktop after native consent."""
import argparse
import ctypes
from ctypes import wintypes as win
import json
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
from tempfile import TemporaryDirectory

from signaling_fixture import windows_client, broker, wsl_path
from verify_apps import SRC_ROOT, child_pids, support_code, user, wait, window
from verify_host_disconnect import consent_window
from verify_windows_host_launcher import sharing_bar


def output(process):
    lines = queue.Queue()

    def read():
        for raw in process.stdout:
            lines.put(raw.decode("utf-8", errors="replace").strip())
        lines.put(None)

    threading.Thread(target=read, daemon=True).start()
    return lines


def expect(lines, prefix, timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            line = lines.get(timeout=max(.01, deadline - time.monotonic()))
        except queue.Empty:
            break
        if line is not None and line.startswith(prefix):
            return line
        if line is None or line.startswith("VIEWER_EXIT"):
            raise RuntimeError(f"Process ended while waiting for {prefix}: {line}")
    raise RuntimeError("Timed out waiting for " + prefix)


def verify(args, profile):
    host_bin = windows_client(args.bin, "host")
    host = subprocess.Popen([host_bin, "--role=host", f"--signaling-config={profile}"])
    peer = challenge = hwnd = None
    try:
        hwnd = wait(lambda: window(host), "No Host window")
        code = wait(lambda: support_code(hwnd), "No support code")
        helper = wsl_path(Path(__file__).with_name("linux_gesture_peer.py"))
        peer = subprocess.Popen(["wsl.exe", "-d", args.distro, "--cd", "/", "--exec",
                                 "xvfb-run", "-a", "dbus-run-session", "--",
                                 "/usr/bin/python3", "-B", "-u", helper, args.viewer,
                                 wsl_path(profile), args.xdotool],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        events = output(peer)
        peer.stdin.write((code + "\n").encode("ascii"))
        peer.stdin.flush()

        def command(op, **fields):
            peer.stdin.write((json.dumps(dict(op=op, **fields)) + "\n").encode("ascii"))
            peer.stdin.flush()

        def first_frame(attempt):
            def visible_prompt():
                for pid in child_pids(host.pid, host_bin.name):
                    if consent_window(pid):
                        return pid

            pid = wait(visible_prompt, "Host did not show its native consent dialog")
            if not sharing_bar(pid):
                print(f"HOST_REQUEST {attempt}: click Share on Windows", flush=True)
            frame = expect(events, "FIRST_FRAME ", 100)
            print(frame, flush=True)
            return pid, frame.split()[1]

        def original_window_idle():
            command("idle")
            print(expect(events, "LAUNCHER_IDLE ", 45), flush=True)

        pid, size = first_frame(1)
        if args.reconnect:
            wait(lambda: sharing_bar(pid), "Missing Host sharing bar")
            print("STOP_NOW: click Stop sharing on the Windows Host", flush=True)

            def renewed():
                current = support_code(hwnd)
                return current if current and current != code else None

            new_code = wait(renewed, "Original Host did not generate a new code", 180)
            wait(lambda: pid not in child_pids(host.pid, host_bin.name),
                 "Previous Host session child still running")
            original_window_idle()
            command("connect", code=new_code)
            first_frame(2)
            print("PASS same GTK launcher reconnected with a new Host code and displayed a second frame",
                  flush=True)
            return

        fw, fh = map(int, size.split("x"))

        def action(op, timeout=12, **args):
            command(op, **args)
            return expect(events, "ACK", timeout)

        action("prepare", frame=(fw, fh))
        script = Path(__file__).with_name("verify_remote_gestures.ps1")
        challenge = subprocess.Popen(["pwsh", "-NoProfile", "-STA", "-File", script, "-ReportTestPoints"],
                                     stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW)
        results = output(challenge)
        width, height = user.GetSystemMetrics(0), user.GetSystemMetrics(1)
        user.WindowFromPoint.argtypes = [win.POINT]
        user.WindowFromPoint.restype = win.HWND

        def point(name):
            line = expect(results, "POINT " + name + " ")
            _, _, x, y = line.split()
            return int(x), int(y)

        def target(p):
            # Skip input if another application is covering the challenge.
            proc = win.DWORD()
            front = user.WindowFromPoint(win.POINT(*p))
            user.GetWindowThreadProcessId(front, ctypes.byref(proc))
            if proc.value != challenge.pid:
                raise RuntimeError("Host test target is obscured")
            return p[0] / (width - 1), p[1] / (height - 1)

        right, source, drop, edit = [point(n) for n in ("RIGHT", "SOURCE", "TARGET", "EDIT")]
        expect(results, "EXTENDED_WINDOW_READY")
        time.sleep(2.5)  # Allow the Host's local-input priority interval to expire.
        action("right", point=target(right))
        action("click", point=target(point("MENU")))
        print(expect(results, "PASS RIGHT_CONTEXT_MENU"), flush=True)
        action("select", point=target(edit))
        shortcut_error = None
        try:
            print(expect(results, "PASS CTRL_A_SELECT_ALL_AND_RELEASE"), flush=True)
        except RuntimeError as error:
            shortcut_error = error
            print(error, flush=True)
        action("press", point=target(source))
        try:
            print(expect(results, "GESTURE LEFT_DOWN"), flush=True)
            action("move", point=target((source[0] + 20, source[1])))
            print(expect(results, "GESTURE DRAG_START"), flush=True)
            action("move", point=target(drop))
            print(expect(results, "GESTURE DRAG_ENTER"), flush=True)
        finally:
            # Release even if the Host never enters its drag loop.
            action("release")
        print(expect(results, "PASS LEFT_DRAG_DROP"), flush=True)
        if shortcut_error:
            raise shortcut_error
        if args.host_files:
            from session_file_checks import verify_files
            challenge.terminate()
            challenge.wait(timeout=8)
            verify_files(hwnd, action, args.check_local_restart, args.host_send_only)
        user.PostMessageW(hwnd, 0x0010, 0, 0)
        host.wait(timeout=20)
        hwnd = None
        original_window_idle()
        print("PASS Host ended sharing and the original Linux Viewer returned to Connect", flush=True)
    finally:
        if challenge and challenge.poll() is None:
            challenge.terminate()
            challenge.wait(timeout=8)
        if hwnd and host.poll() is None:
            user.PostMessageW(hwnd, 0x0010, 0, 0)
        if peer:
            peer.stdin.close()
            try:
                peer.wait(timeout=12)
            except subprocess.TimeoutExpired:
                peer.kill()
                peer.wait()
        if host.poll() is None:
            try:
                host.wait(timeout=10)
            except subprocess.TimeoutExpired:
                host.terminate()
                host.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=SRC_ROOT / "out/remote_desktop_release")
    parser.add_argument("--viewer", required=True, help="Absolute Linux wRemoteDesktop path in WSL")
    parser.add_argument("--signaling-bin", type=Path, help="Directory containing the signaling service")
    parser.add_argument("--host-files", action="store_true", help="Verify customer-only actions and both file directions")
    parser.add_argument("--host-send-only", action="store_true", help="With --host-files, start with the customer's outgoing file")
    parser.add_argument("--check-local-restart", action="store_true", help="Wait for the customer to click restart and decline UAC")
    parser.add_argument("--distro", default="Ubuntu")
    parser.add_argument("--xdotool", default="xdotool", help="xdotool command inside WSL")
    parser.add_argument("--config", type=Path, help="Use an existing signaling.conf reachable from both hosts")
    parser.add_argument("--reconnect", action="store_true",
                        help="Test two first frames in one real launcher; requires two local approvals and one stop")
    args = parser.parse_args()
    if args.reconnect and (args.host_files or args.check_local_restart):
        parser.error("--reconnect runs separately from gesture and file checks")
    if args.host_send_only and not args.host_files:
        parser.error("--host-send-only requires --host-files")
    args.bin = args.bin.resolve()
    user.SetProcessDPIAware()
    user.IsWindowVisible.argtypes = [win.HWND]
    if args.config:
        verify(args, args.config.resolve(strict=True))
    else:
        with TemporaryDirectory() as tmp, broker(args.signaling_bin or args.bin, Path(tmp)) as profile:
            verify(args, profile)
