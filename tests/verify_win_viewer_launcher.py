"""Run against win_viewer_launcher_fixture.exe on a Windows desktop."""
import argparse
from pathlib import Path
import subprocess
import time

from verify_apps import click, enter, read_text, user, value, video_window, wait, window


def exercise(executable, check_timeout):
    process = subprocess.Popen([executable, "--role=viewer"])
    hwnd = None
    try:
        hwnd = wait(lambda: window(process), "missing Win32 launcher")
        button = user.GetDlgItem(hwnd, 2102)
        english = value(hwnd, 2102) == "Connect"

        def expect(control, zh, en, seconds=10):
            expected = en if english else zh
            wait(lambda: value(hwnd, control) == expected,
                 f"missing {expected!r} in control {control}", seconds)

        def start(code):
            assert window(process) == hwnd, "launcher replaced"
            expect(2102, "连接对方", "Connect")
            enter(hwnd, code)
            click(hwnd, 2102)

        def stop(connected):
            if connected:
                expect(2102, "断开连接", "Disconnect")
            else:
                expect(2102, "取消连接", "Cancel connection")
            click(hwnd, 2102)
            if connected:
                expect(2105, "已断开连接。", "Disconnected.")
            else:
                expect(2105, "本次连接请求已取消。", "Connection request canceled.")
            assert value(hwnd, 2101) == ("" if connected else "111111111111")
            assert bool(user.IsWindowEnabled(button)) == (not connected)

        assert not user.IsWindowEnabled(button)
        enter(hwnd, "short")
        assert not user.IsWindowEnabled(button)
        expect(2105, "格式有误，请输入 12 位协助码或完整邀请。", "Enter a 12-digit code or the full invitation.")
        start("111111111111")
        expect(2105, "等待对方确认共享。", "Waiting for the other person to allow sharing.")
        stop(False)
        start("333333333333")
        expect(2105, "对方已拒绝共享。", "The other person declined to share.")
        expect(2102, "连接对方", "Connect")
        assert value(hwnd, 2101) == "333333333333"
        start("666666666666")
        expect(2105, "本次会话已结束。", "Session ended.")
        expect(2102, "连接对方", "Connect")
        assert value(hwnd, 2101) == "" and not user.IsWindowEnabled(button)
        print("PASS: Host stopped after a frame, session ended and code cleared", flush=True)
        for code, size in (("222222222222", "640x480"), ("444444444444", "1280x720")):
            start(code)
            expect(2105, f"已显示远程桌面 {size}", f"Remote desktop displayed at {size}")
            assert value(hwnd, 2101) == ""
            wait(lambda: value(hwnd, 2143), "missing session duration")
            desktop = wait(lambda: video_window(process.pid, executable.name), "missing fixture window")
            assert user.IsWindowEnabled(user.GetDlgItem(hwnd, 2144))
            chat = user.GetDlgItem(hwnd, 2145)
            assert bool(user.IsWindowEnabled(chat)) == (code == "222222222222")
            if user.IsWindowEnabled(chat):
                click(hwnd, 2145)
                wait(lambda: read_text(desktop) == "Chat requested", "chat command went to the wrong child")
            stop(True)
            assert not user.IsWindowVisible(chat)
        print("PASS: input, cancel, decline, two frames and disconnects in one HWND",
              flush=True)

        if check_timeout:
            start("555555555555")
            begin = time.monotonic()
            expect(2105, "正在断开连接…", "Disconnecting…", 75)
            ending = time.monotonic()
            expect(2105, "未能建立连接，请检查对方的共享状态或索取新协助码。",
                   "Connection failed. Check the host or ask for a new code.", 15)
            grace = time.monotonic() - ending
            assert ending - begin >= 59 and grace >= 7
            assert window(process) == hwnd and value(hwnd, 2101) == "555555555555"
            print(f"PASS: startup timeout {ending-begin:.1f}s, Job grace {grace:.1f}s")
    finally:
        if hwnd:
            user.PostMessageW(hwnd, 0x0010, 0, 0)
        try:
            process.wait(timeout=12)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    assert process.returncode == 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("--check-timeout", action="store_true")
    args = parser.parse_args()
    exercise(args.fixture.resolve(), args.check_timeout)
