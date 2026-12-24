"""Run under dbus-run-session and xvfb-run with a Linux Release directory."""
import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile

from verify_linux_shell import Atspi, descendants, wait, window


def check_keyboard(dialog, minutes, save):
    from linux_conversation_peer import Keyboard

    keys = Keyboard()
    keys.focus(dialog.get_name())

    def state(node, flag):
        return node.get_state_set().contains(flag)

    def visible(role):
        return [n for n in descendants(dialog) if n.get_role() == role and
                state(n, Atspi.StateType.SHOWING)]

    def focused(node):
        wait(lambda: state(node, Atspi.StateType.FOCUSED),
             f"Missing keyboard focus on {node.get_name()}")

    def check_bounds():
        outer = dialog.get_extents(Atspi.CoordType.SCREEN)
        rects = []
        for role in (Atspi.Role.COMBO_BOX, Atspi.Role.TOGGLE_BUTTON, Atspi.Role.LABEL,
                     Atspi.Role.PUSH_BUTTON):
            for node in visible(role):
                rect = node.get_extents(Atspi.CoordType.SCREEN)
                assert rect.width > 0 and rect.height > 0
                assert outer.x <= rect.x and outer.y <= rect.y, node.get_name()
                assert rect.x + rect.width <= outer.x + outer.width, node.get_name()
                assert rect.y + rect.height <= outer.y + outer.height, node.get_name()
                for other in rects:
                    assert (rect.x >= other.x + other.width or
                            rect.y >= other.y + other.height or
                            other.x >= rect.x + rect.width or
                            other.y >= rect.y + rect.height), node.get_name()
                rects.append(rect)

    pages = visible(Atspi.Role.LIST_ITEM)
    assert len(pages) == 4
    cancel, apply = visible(Atspi.Role.PUSH_BUTTON)
    focused(pages[0])
    assert not state(apply, Atspi.StateType.SENSITIVE)
    for index, count in enumerate((4, 3, 2, 0)):
        if index:
            keys.key("Down")
        wait(lambda: state(pages[index], Atspi.StateType.SELECTED),
             f"Could not select page {index}")
        fields = visible(Atspi.Role.COMBO_BOX) + visible(Atspi.Role.TOGGLE_BUTTON)
        assert len(fields) == count
        enabled = (4, 2, 2, 0)[index]
        assert sum(state(n, Atspi.StateType.SENSITIVE) for n in fields) == enabled
        check_bounds()
        if index == 0:
            keys.key("Tab")
            keys.key("Tab")
            keys.key("Home")
            if minutes == 60:
                # End selects unlimited sharing.
                keys.key("Down")
                keys.key("Down")
            wait(lambda: state(apply, Atspi.StateType.SENSITIVE), "No draft")
            keys.key("Shift_L", "Tab")
            keys.key("Shift_L", "Tab")
            focused(pages[0])
        # GTK places focus on the combo's internal button. Verify the
        # number of tab stops by walking directly to Cancel.
        for _ in range(enabled + 1):
            keys.key("Tab")
        focused(cancel)
        if index != 3:
            keys.key("Tab")
            focused(apply)
        else:
            assert not state(apply, Atspi.StateType.SENSITIVE)
        keys.key("Tab")
        focused(pages[index])
    for _ in range(3):
        keys.key("Up")
    focused(pages[0])
    assert state(pages[0], Atspi.StateType.SELECTED)
    reminder = sorted(visible(Atspi.Role.COMBO_BOX),
                      key=lambda n: n.get_extents(Atspi.CoordType.SCREEN).y)[1]
    assert reminder.get_selected_child(0).get_name() in (
        f"每 {minutes} 分钟", f"Every {minutes} min")
    keys.key("Shift_L", "Tab")
    focused(apply)
    keys.key("Return" if save else "Escape")


def run(binaries, config, keyboard=False):
    # Both launchers and their children use the same isolated user preference.
    env = dict(os.environ, XDG_CONFIG_HOME=str(config), LANGUAGE="fr:en",
               LC_ALL="C.UTF-8", GTK_A11Y="1", NO_AT_BRIDGE="0",
               GDK_BACKEND="x11", XDG_SESSION_TYPE="x11")
    pref = config / "wRD" / "settings.json"
    legacy = pref.with_name("language")
    legacy.parent.mkdir()
    legacy.write_text("en-US")
    binary = binaries / "wRemoteDesktop"

    def frame(process, menu):
        root = wait(lambda: window(process, "wRemoteDesktop"), "Missing launcher")
        wait(lambda: any(n.get_name() == menu for n in descendants(root)),
             f"Missing {menu}")
        return root

    def find(root, role, name=None):
        return next((node for node in descendants(root) if node.get_role() == role and
                     (name is None or node.get_name() == name)), None)

    def open_settings(root):
        bar = find(root, Atspi.Role.MENU_BAR)
        assert bar and not find(root, Atspi.Role.COMBO_BOX), "Expected a menu bar without a language combo box"
        settings = bar.get_child_at_index(0)
        assert settings.get_name() in ("菜单", "Menu") and settings.do_action(0)
        command = settings.get_child_at_index(0)
        assert "Settings" in command.get_name() and command.do_action(0)
        return wait(lambda: find(root.get_application(), Atspi.Role.DIALOG),
                    "Missing preferences dialog")

    def navigate(root, minutes):
        original = pref.read_bytes()
        for save in (False, True):
            dialog = open_settings(root)
            check_keyboard(dialog, minutes, save)
            wait(lambda: not find(root.get_application(), Atspi.Role.DIALOG),
                 "Settings still open")
            if save:
                assert json.loads(pref.read_text())["host"]["reminderMinutes"] == minutes
            else:
                assert pref.read_bytes() == original
        print("PASS GTK settings keyboard navigation, discard and save", minutes)

    def select(root, index):
        dialog = open_settings(root)
        language = wait(lambda: find(dialog, Atspi.Role.COMBO_BOX, "Language / 语言") or
                        find(dialog, Atspi.Role.COMBO_BOX, "语言 / Language"),
                        "Missing language picker")
        assert language.select_child(index)
        button = wait(lambda: find(dialog, Atspi.Role.PUSH_BUTTON, "Save") or
                      find(dialog, Atspi.Role.PUSH_BUTTON, "保存"), "Missing Save")
        assert button.do_action(0)
        wait(lambda: pref.exists() and json.loads(pref.read_text())["language"] ==
             ["system", "zh-CN", "en-US"][index], "Language not saved")
        assert legacy.read_text() == "en-US"

    def status(root, value):
        wait(lambda: find(root, Atspi.Role.LABEL, value), value)

    host = subprocess.Popen([binary], env=env)
    viewer = subprocess.Popen([binary, "--role=viewer"], env=env)
    try:
        launcher = frame(viewer, "Menu")
        other = frame(host, "Menu")
        entry = find(launcher, Atspi.Role.TEXT)
        assert entry and entry.set_text_contents("123")
        status(launcher, "Enter a 12-digit code or the full invitation.")
        select(other, 1)
        frame(host, "菜单")
        if keyboard:
            navigate(other, 60)
        frame(viewer, "菜单")
        status(launcher, "格式有误，请输入 12 位协助码或完整邀请。")
        assert Atspi.Text.get_text(entry, 0, -1) == "123" and json.loads(pref.read_text())["language"] == "zh-CN"

        # Hold the TLS handshake open. Changing language must keep the same
        # worker, socket, input and cancel action until explicitly canceled.
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            listener.settimeout(10)
            invitation = (f"RDI1|127.0.0.1|{listener.getsockname()[1]}|" +
                          "a" * 43 + "|" + "b" * 22 + "|123456789012")
            assert entry.set_text_contents(invitation)
            button = find(launcher, Atspi.Role.PUSH_BUTTON, "连接")
            assert button.do_action(0)
            connection, _ = listener.accept()
            with connection:
                children = Path(f"/proc/{viewer.pid}/task/{viewer.pid}/children")
                before = children.read_text().split()
                assert before
                select(launcher, 2)
                frame(viewer, "Menu")
                frame(host, "Menu")
                wait(lambda: button.get_name() == "Cancel connection", "Pending action lost")
                assert children.read_text().split() == before
                assert Atspi.Text.get_text(entry, 0, -1) == invitation
                assert button.do_action(0)
                status(launcher, "Connection request canceled.")
        select(other, 1)
        status(launcher, "本次连接请求已取消。")
        viewer.terminate()
        viewer.wait(timeout=10)
        viewer = subprocess.Popen([binary, "--role=viewer"], env=env)
        launcher = frame(viewer, "菜单")
        select(launcher, 0)
        frame(viewer, "Menu")
        assert json.loads(pref.read_text())["language"] == "system"
        if keyboard:
            navigate(launcher, 15)
        for languages, expected in [("fr:zh_CN:en", "菜单"),
                                    ("fr:de", "Menu")]:
            viewer.terminate()
            viewer.wait(timeout=10)
            viewer = subprocess.Popen([binary, "--role=viewer"],
                                      env=dict(env, LANGUAGE=languages))
            frame(viewer, expected)
    finally:
        for process in (viewer, host):
            process.terminate()
            process.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--keyboard", action="store_true",
                        help="Send XTEST keys on a private Xvfb display only")
    args = parser.parse_args()
    Atspi.init()
    with tempfile.TemporaryDirectory() as directory:
        run(args.bin.resolve(), Path(directory), args.keyboard)
    print("PASS native language selection, persistence, session continuity and cancellation")
