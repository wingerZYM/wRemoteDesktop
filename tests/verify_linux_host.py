"""Windows Viewer to a dedicated X11 or Wayland Host. A person approves on the Host."""
import argparse
import ctypes
from ctypes import wintypes
from datetime import datetime
from pathlib import Path
import subprocess
import tempfile
import time

from signaling_fixture import broker, post
from verify_apps import click, enter, user, value, video_window, wait
from verify_linux_gestures import expect, output
from verify_viewer_status import launcher
from verify_windows_viewer_disconnect import owner


def note(message):
    print(datetime.now().astimezone().isoformat(timespec="milliseconds"), message, flush=True)


def check_remote_input(video, frame_size, points, events):
    width, height = map(int, frame_size.split("x"))
    button_x, button_y, entry_x, entry_y = points
    rect = wintypes.RECT()
    user.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    assert user.GetClientRect(video, ctypes.byref(rect))
    scale = min(1, rect.right / width, rect.bottom / height)

    def mouse_click(x, y):
        px = round((rect.right - width * scale) / 2 + x * scale)
        py = round((rect.bottom - height * scale) / 2 + y * scale)
        point = px | (py << 16)
        for message, keys in ((0x0200, 0), (0x0201, 1), (0x0202, 0)):
            user.SendMessageW(video, message, keys, point)
            time.sleep(0.07)

    user.SetForegroundWindow(video)
    # Chromium briefly suppresses remote pointer input after local input,
    # including the local click that approved sharing.
    time.sleep(2.2)
    for attempt in range(4):
        mouse_click(button_x, button_y)
        try:
            note(expect(events, "CLICKED ", 4))
            break
        except RuntimeError:
            if attempt == 3:
                raise
    mouse_click(entry_x, entry_y)
    for char in "WRD42":
        key = ord(char)
        scan = user.MapVirtualKeyW(key, 0) << 16
        user.SendMessageW(video, 0x0100, key, scan | 1)
        user.SendMessageW(video, 0x0101, key, scan | 0xc0000001)
    note(expect(events, "TYPED wrd42", 15))


def verify(hwnd, peer, profile, mode):
    def send(data):
        peer.stdin.write((data + "\n").encode("ascii"))
        peer.stdin.flush()

    def frame_status():
        status = value(hwnd, 2105)
        if status.startswith("已显示远程桌面 "):
            return status
        if value(hwnd, 2102) in ("连接", "连接对方"):
            raise RuntimeError(status)

    events = output(peer)
    send(profile.read_text().strip())
    code = expect(events, "CODE ", 35).split()[1]
    enter(hwnd, code)
    click(hwnd, 2102)
    wait(lambda: value(hwnd, 2105) == "等待对方确认共享。", "Viewer did not reach consent")
    note(expect(events, "PROMPT ", 40))

    if mode == "input":
        frame = wait(frame_status, "Windows did not receive a desktop frame", 85)
        note(frame)
        assert value(hwnd, 2102) == "断开连接"
        send("input")
        points = map(int, expect(events, "POINTS ", 25).split()[1:])
        video = wait(lambda: video_window(owner(hwnd)), "Viewer video window missing")
        check_remote_input(video, frame.split()[-1], points, events)
        user.SetForegroundWindow(hwnd)
        click(hwnd, 2102)
        expected = "已断开连接。"
    elif mode == "withdraw":
        click(hwnd, 2102)
        send(mode)
        expected = "本次连接请求已取消。"
    else:
        send(mode)
        expected = ("对方已拒绝共享。" if mode == "decline" else
                    "对方未在规定时间内确认共享，请索取新协助码。")

    wait(lambda: value(hwnd, 2105) == expected, "Viewer did not show " + expected, 75)
    note("Windows Viewer " + expected)
    note(expect(events, "IDLE ", 30))
    assert peer.wait(timeout=12) == 0
    assert post(profile, "/assist/claim", code)[0] == 404
    note("PASS old code revoked")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--signaling-bin", type=Path, required=True)
    parser.add_argument("--address", required=True)
    options = parser.add_mutually_exclusive_group()
    for mode in ("withdraw", "decline", "timeout"):
        options.add_argument("--" + mode, dest="mode", action="store_const", const=mode)
    parser.set_defaults(mode="input")
    parser.add_argument("peer", nargs=argparse.REMAINDER, help="Command starting linux_host_x11_peer.py")
    args = parser.parse_args()
    if not args.peer:
        parser.error("supply a command that starts linux_host_x11_peer.py")
    user.SetForegroundWindow.argtypes = [wintypes.HWND]
    options = ("--listen-address=" + args.address, "--advertise-host=" + args.address)
    with tempfile.TemporaryDirectory() as tmp, broker(args.signaling_bin, Path(tmp), options=options) as profile:
        with launcher(args.viewer.resolve(), profile) as hwnd:
            peer = subprocess.Popen(args.peer, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            try:
                verify(hwnd, peer, profile, args.mode)
            finally:
                peer.stdin.close()
                try:
                    peer.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    peer.terminate()
                    peer.wait(timeout=8)


if __name__ == "__main__":
    main()
