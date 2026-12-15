"""Exercise the Linux Host and Viewer windows under an AT-SPI desktop session."""
import argparse
import os
import tempfile
from pathlib import Path
import re
import socket
import subprocess
import time

import gi
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, GLib


def wait(read, message, seconds=12):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        result = read()
        if result:
            return result
        time.sleep(0.1)
    raise RuntimeError(message)


def descendants(node):
    yield node
    for index in range(node.get_child_count()):
        child = node.get_child_at_index(index)
        if child is not None:
            yield from descendants(child)


def conversation_text(history):
    if not history:
        return ""
    return "\n".join(n.get_name() for n in descendants(history)
                     if n.get_role() == Atspi.Role.LABEL)


def window(process, title, *, with_chromium=False):
    if process.poll() is not None:
        raise RuntimeError(f"{process.args[0]} exited before showing its window")
    return window_for_pid(process.pid, title, with_chromium=with_chromium)


def window_for_pid(pid, title, *, with_chromium=False):
    suffix = r" \([1-9][0-9]*\)" if with_chromium else ""
    pattern = re.compile(re.escape(title) + suffix)
    desktop = Atspi.get_desktop(0)
    for index in range(desktop.get_child_count()):
        app = desktop.get_child_at_index(index)
        try:
            if app.get_process_id() == pid:
                roles = (Atspi.Role.FRAME, Atspi.Role.WINDOW, Atspi.Role.DIALOG,
                         Atspi.Role.FILE_CHOOSER)
                return next((n for n in descendants(app) if n.get_role() in roles
                             and pattern.fullmatch(n.get_name() or "")), None)
        except GLib.Error:
            continue
    return None


def verify(bin_dir, role):
    binary = bin_dir / "wRemoteDesktop"
    program, version = subprocess.check_output([binary, "--version"], text=True, timeout=5).split()
    assert program == binary.name
    command = [binary, f"--role={role}"]
    if role == "host":
        command.append("--signaling-config=/dev/null")
    with subprocess.Popen(command) as process:
        try:
            root = wait(lambda: window(process, "wRemoteDesktop"), f"{role} window missing")
            wait(lambda: any(n.get_name().startswith(f"v{version} (") for n in descendants(root)),
                 "Missing client and Chromium version")
            def has_status(message):
                return any(n.get_role() == Atspi.Role.LABEL and message in n.get_name()
                           for n in descendants(root))

            if role == "host":
                wait(lambda: any(n.get_role() == Atspi.Role.PUSH_BUTTON and
                                 n.get_name() in ("停止协助", "生成新协助码")
                                 for n in descendants(root)), "Host session button missing")
            else:
                entry = next(n for n in descendants(root)
                             if n.get_state_set().contains(Atspi.StateType.EDITABLE))
                entry.set_text_contents("invalid")
                wait(lambda: has_status("格式有误"), "invalid invitation accepted")
                button = next(n for n in descendants(root)
                              if n.get_role() == Atspi.Role.PUSH_BUTTON and n.get_name() == "连接")

                def click(label):
                    wait(lambda: button.get_name() == label and
                         button.get_state_set().contains(Atspi.StateType.SENSITIVE),
                         f"{label} button was not available")
                    assert button.do_action(0), f"{label} action failed"

                def enter_invitation(port):
                    invitation = f"RDI1|127.0.0.1|{port}|" + "a" * 43 + "|" + "b" * 22 + "|123456789012"
                    assert entry.set_text_contents(invitation)
                    wait(lambda: has_status("可以连接"), "valid invitation rejected")

                # Hold a real TLS handshake open while the user cancels from the launcher.
                with socket.socket() as listener:
                    listener.bind(("127.0.0.1", 0))
                    listener.listen()
                    listener.settimeout(10)
                    enter_invitation(listener.getsockname()[1])
                    click("连接")
                    connection, _ = listener.accept()
                    with connection:
                        click("取消连接")
                        wait(lambda: has_status("连接请求已取消"), "cancel did not finish")
                # The same window must accept a new invitation and report its own result.
                with socket.socket() as unused:
                    unused.bind(("127.0.0.1", 0))
                    enter_invitation(unused.getsockname()[1])
                    click("连接")
                    wait(lambda: has_status("无法连接信令服务"), "session child did not report unreachable")
            print(f"PASS Linux {role} window and status", flush=True)
        finally:
            if process.poll() is None:
                process.terminate()


def verify_session_controls(binary, check_timeout):
    with subprocess.Popen([binary, "--role=viewer"]) as process:
        try:
            root = wait(lambda: window(process, "wRemoteDesktop"),
                        "Viewer fixture window missing")
            entry = next(n for n in descendants(root) if n.get_role() == Atspi.Role.TEXT)
            button = next(n for n in descendants(root) if n.get_role() == Atspi.Role.PUSH_BUTTON
                          and n.get_name() == "连接")
            status = next(n for n in descendants(root) if n.get_role() == Atspi.Role.LABEL
                          and n.get_name() == "请输入被控端显示的 12 位协助码。")

            def sensitive(widget):
                return widget.get_state_set().contains(Atspi.StateType.SENSITIVE)

            def expect(message, action, editable, enabled=True):
                wait(lambda: status.get_name() == message and button.get_name() == action and
                     sensitive(button) == enabled and sensitive(entry) == editable,
                     f"Expected {message} / {action}, editable={editable}")

            for code, active, action, result in (
                ("111111111111", "等待对方确认共享。", "取消连接", "本次连接请求已取消。"),
                ("333333333333", None, None, "对方已拒绝共享。"),
                ("222222222222", "已显示远程桌面 640x480", "断开连接", "已断开连接。"),
                ("444444444444", "已显示远程桌面 1280x720", "断开连接", "已断开连接。"),
            ):
                assert entry.set_text_contents(code)
                expect("可以连接 · 共享前需要对方确认", "连接", True)
                assert button.do_action(0)
                if action:
                    expect(active, action, False)
                    assert button.do_action(0)
                connected = action == "断开连接"
                expect(result, "连接", True, enabled=not connected)
                assert Atspi.Text.get_text(entry, 0, -1) == ("" if connected else code)
            if check_timeout:
                assert entry.set_text_contents("555555555555") and button.do_action(0)
                start = time.monotonic()
                wait(lambda: status.get_name() == "正在断开连接…", "Missing startup timeout", 72)
                grace = time.monotonic()
                expect("未能建立连接，请检查对方的共享状态或索取新协助码。", "连接", True)
                assert grace - start >= 59 and time.monotonic() - grace >= 7
                print("PASS GTK startup timeout and forced cleanup", flush=True)
            print("PASS same GTK window: cancel, first frame, disconnect, refusal, new-code first frame",
                  flush=True)
        finally:
            process.terminate()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--viewer-fixture", type=Path, help="also exercise controlled child sessions in the GTK launcher")
    parser.add_argument("--check-timeout", action="store_true")
    args = parser.parse_args()
    Atspi.init()
    with tempfile.TemporaryDirectory() as config:
        os.environ.update(XDG_CONFIG_HOME=config, LANGUAGE="zh_CN", LC_ALL="C.UTF-8")
        for role in ("host", "viewer"):
            verify(args.bin.resolve(), role)
        if args.viewer_fixture:
            verify_session_controls(args.viewer_fixture.resolve(), args.check_timeout)
