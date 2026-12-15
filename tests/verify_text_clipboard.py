"""Verify independent system clipboards through a real Windows Host and Linux Viewer.

The test replaces the Windows clipboard with test strings. Click Share on the Host when prompted.
Run from Windows with WSL, Xvfb and python3-gi installed in the specified distribution.
"""
import argparse
import ctypes
from ctypes import wintypes as win
import hashlib
import json
from pathlib import Path
import queue
import subprocess
import threading
import time
from tempfile import TemporaryDirectory

from signaling_fixture import windows_client, broker, wsl_path

from verify_apps import awaiting_host_consent, DEFAULT_BIN, user, value, wait, window, support_code


class WindowsEdit:
    """Copy and paste through an actual multiline Windows edit control."""
    def __init__(self):
        user.CreateWindowExW.argtypes = [win.DWORD, win.LPCWSTR, win.LPCWSTR, win.DWORD,
                                        ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                        win.HWND, win.HMENU, win.HINSTANCE, win.LPVOID]
        user.CreateWindowExW.restype = win.HWND
        user.DestroyWindow.argtypes = [win.HWND]
        user.SetWindowTextW.argtypes = [win.HWND, win.LPCWSTR]
        # ES_AUTOVSCROLL allows WM_PASTE to insert more lines than fit on screen.
        self.hwnd = user.CreateWindowExW(0, "EDIT", "", 0x80000044, 0, 0, 160, 100,
                                         None, None, None, None)
        if not self.hwnd:
            raise ctypes.WinError()
        user.SendMessageW(self.hwnd, 0x00C5, 2 * 1024 * 1024, 0)

    def copy(self, text):
        user.SetWindowTextW(self.hwnd, text.replace("\n", "\r\n"))
        user.SendMessageW(self.hwnd, 0x00B1, 0, -1)
        user.SendMessageW(self.hwnd, 0x0301, 0, 0)

    def paste(self):
        user.SetWindowTextW(self.hwnd, "")
        user.SendMessageW(self.hwnd, 0x0302, 0, 0)
        length = user.SendMessageW(self.hwnd, 0x000E, 0, 0)
        buffer = ctypes.create_unicode_buffer(length + 1)
        user.SendMessageW(self.hwnd, 0x000D, len(buffer), ctypes.addressof(buffer))
        return buffer.value.replace("\r\n", "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=windows_client(DEFAULT_BIN, "host"))
    parser.add_argument("--viewer", type=Path, default=DEFAULT_BIN / "linux-x64" / "wRemoteDesktop")
    parser.add_argument("--distro", default="Ubuntu")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, broker(args.host.resolve().parent, Path(tmp)) as profile:
        verify(args, profile)


def verify(args, profile):
    helper = wsl_path(Path(__file__).with_name("linux_clipboard_peer.py"))
    cmd = ["wsl.exe", "-d", args.distro, "--exec", "xvfb-run", "-a", "/usr/bin/python3",
           "-B", "-u", helper, wsl_path(args.viewer), wsl_path(profile)]
    edit = WindowsEdit()
    host = subprocess.Popen([str(args.host.resolve()), "--role=host", f"--signaling-config={profile}"], cwd=args.host.resolve().parent)
    hwnd = None
    peer = None
    lines = queue.Queue()

    connected = False
    first_frame = None

    def expect(prefix, timeout=12, monitor=False):
        nonlocal connected, first_frame
        deadline = time.monotonic() + timeout
        notified = False
        while time.monotonic() < deadline:
            if monitor and not notified and awaiting_host_consent(value(hwnd, 2105)):
                print("HOST_REQUEST: click Share on Windows", flush=True)
                notified = True
            try:
                line = lines.get(timeout=0.1)
            except queue.Empty:
                continue
            if line == "CONNECTED":
                connected = True
            if line.startswith("FIRST_FRAME "):
                first_frame = line
            if monitor and connected and first_frame:
                return first_frame
            if not monitor and line.startswith(prefix):
                return line
            if line == "EOF" or line.startswith("CONNECTION_FAILED") or (
                    line.startswith("VIEWER_EXIT") and monitor):
                raise RuntimeError("Viewer closed before " + prefix)
        raise RuntimeError("Timed out waiting for " + prefix)

    def request(op, text=None):
        peer.stdin.write((json.dumps({"op": op, "text": text}) + "\n").encode())
        peer.stdin.flush()
        return expect("DIGEST " if op == "digest" else "ACK")

    def viewer_has(text):
        return request("digest") == "DIGEST " + hashlib.sha256(text.encode()).hexdigest()

    try:
        hwnd = wait(lambda: window(host), "Host window missing")
        invite = wait(lambda: support_code(hwnd),
                      "Host invitation missing")
        before = "Windows before connection"
        edit.copy(before)
        peer = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        def read_lines():
            for raw in peer.stdout:
                lines.put(raw.decode("ascii").strip())
            lines.put("EOF")
        threading.Thread(target=read_lines, daemon=True).start()
        peer.stdin.write((invite + "\n").encode("ascii"))
        peer.stdin.flush()
        del invite
        print(expect("FIRST_FRAME and CONNECTED", 95, monitor=True), flush=True)
        assert viewer_has("Viewer before connection") and edit.paste() == before
        a, b = "从控制端复制 🐧\n第二行 A", "从被控端复制 🪟\n第二行 B"
        edit.copy(b)
        wait(lambda: viewer_has(b), "Initial Host to Viewer copy failed", 10)
        print("PASS Windows Host to Linux Viewer", flush=True)
        request("copy", a)
        assert viewer_has(a), "Viewer system copy failed"
        wait(lambda: edit.paste() == a, "Viewer to Host failed", 10)
        sequence = user.GetClipboardSequenceNumber()
        time.sleep(0.6)
        assert user.GetClipboardSequenceNumber() == sequence, "Unexpected clipboard echo"
        edit.copy(b)
        wait(lambda: viewer_has(b), "Host to Viewer failed", 10)
        edit.copy(a)
        wait(lambda: viewer_has(a), "Repeated user copy suppressed", 10)
        for s in ["quick 1", "quick 2", b]:
            request("copy", s)
        wait(lambda: edit.paste() == b, "Latest copy lost", 10)
        medium = "0123456789abcdef" * (128 * 1024 // 16)
        edit.copy(medium)
        wait(lambda: viewer_has(medium), "128 KiB Host to Viewer failed", 15)
        request("copy", medium[::-1])
        wait(lambda: edit.paste() == medium[::-1], "128 KiB Viewer to Host failed", 15)
        edit.copy("x" * (300 * 1024))
        time.sleep(0.6)
        assert viewer_has(medium[::-1]), "Oversized Host copy changed destination"
        request("copy", b)
        wait(lambda: edit.paste() == b, "Clipboard stopped after large Host copy", 10)
        request("image")
        time.sleep(0.5)
        assert edit.paste() == b, "Image changed the text destination"
        for size in [300 * 1024, 1024 * 1024 + 1]:
            request("copy", "x" * size)
            time.sleep(0.5)
            assert edit.paste() == b, "Oversized update changed destination"
        request("copy", a)
        wait(lambda: edit.paste() == a, "Clipboard stopped after large text", 10)
        user.PostMessageW(hwnd, 0x0010, 0, 0)
        host.wait(timeout=15)
        hwnd = None
        expect("VIEWER_EXIT", timeout=20)
        request("copy", "Viewer after disconnect")
        time.sleep(0.4)
        assert edit.paste() == a
        print("PASS isolated clipboards, bidirectional Unicode, LF/CRLF, repeated and rapid copy,"
              " echo, size limits and disconnection", flush=True)
    finally:
        if peer:
            peer.stdin.close()
            try:
                peer.wait(timeout=12)
            except subprocess.TimeoutExpired:
                peer.kill()
                peer.wait()
        if hwnd:
            user.PostMessageW(hwnd, 0x10, 0, 0)
        try:
            host.wait(timeout=10 if hwnd else 1)
        except subprocess.TimeoutExpired:
            host.terminate()
            host.wait()
        user.DestroyWindow(edit.hwnd)


if __name__ == "__main__":
    main()
