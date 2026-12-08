"""Run under dbus-run-session and xvfb-run with a Linux Release directory."""
import argparse
import os
from pathlib import Path
import socket
import subprocess
import tempfile

from verify_linux_shell import Atspi, descendants, wait, window


def run(binaries, config):
    # Both launchers and their children use the same isolated user preference.
    env = dict(os.environ, XDG_CONFIG_HOME=str(config), LANGUAGE="fr:en",
               LC_ALL="C.UTF-8", GTK_A11Y="1", NO_AT_BRIDGE="0",
               GDK_BACKEND="x11", XDG_SESSION_TYPE="x11")
    pref = config / "wRD" / "language"
    version = subprocess.check_output([binaries / "wRDViewer", "--version"],
                                      text=True).split()[1]

    def frame(process, title):
        return wait(lambda: window(process, title + " v" + version, with_chromium=True),
                    f"Missing window {title}")

    def find(root, role, name=None):
        return next((node for node in descendants(root) if node.get_role() == role and
                     (name is None or node.get_name() == name)), None)

    def select(root, index):
        bar = find(root, Atspi.Role.MENU_BAR)
        assert bar and not find(root, Atspi.Role.COMBO_BOX), "Expected a menu bar without a language combo box"
        settings = bar.get_child_at_index(0)
        assert settings.get_name() in ("设置", "Settings") and settings.do_action(0)
        language = settings.get_child_at_index(0)
        assert "Language" in language.get_name() and language.do_action(0)
        def choices():
            return [n for n in descendants(language) if n.get_role() == Atspi.Role.RADIO_MENU_ITEM]
        options = wait(choices, "No language choices")
        assert [n.get_name() for n in options[1:]] == ["简体中文", "English"]
        assert options[index].do_action(0), "Language menu action failed"
        wait(lambda: options[index].get_state_set().contains(Atspi.StateType.CHECKED),
             "Selected language was not checked")

    def status(root, value):
        wait(lambda: find(root, Atspi.Role.LABEL, value), value)

    host = subprocess.Popen([binaries / "wRDHost"], env=env)
    viewer = subprocess.Popen([binaries / "wRDViewer"], env=env)
    try:
        launcher = frame(viewer, "Remote Desktop · Viewer")
        other = frame(host, "Remote Desktop · Host")
        entry = find(launcher, Atspi.Role.TEXT)
        assert entry and entry.set_text_contents("123")
        status(launcher, "Enter a 12-digit code or the full invitation.")
        select(other, 1)
        frame(host, "远程桌面 · 被控端")
        frame(viewer, "远程桌面 · 控制端")
        status(launcher, "格式有误，请输入 12 位协助码或完整邀请。")
        assert Atspi.Text.get_text(entry, 0, -1) == "123" and pref.read_text() == "zh-CN"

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
                frame(viewer, "Remote Desktop · Viewer")
                frame(host, "Remote Desktop · Host")
                wait(lambda: button.get_name() == "Cancel connection", "Pending action lost")
                assert children.read_text().split() == before
                assert Atspi.Text.get_text(entry, 0, -1) == invitation
                assert button.do_action(0)
                status(launcher, "Connection request canceled.")
        select(other, 1)
        status(launcher, "本次连接请求已取消。")
        viewer.terminate()
        viewer.wait(timeout=10)
        viewer = subprocess.Popen([binaries / "wRDViewer"], env=env)
        launcher = frame(viewer, "远程桌面 · 控制端")
        select(launcher, 0)
        frame(viewer, "Remote Desktop · Viewer")
        assert pref.read_text() == "system"
        for languages, expected in [("fr:zh_CN:en", "远程桌面 · 控制端"),
                                    ("fr:de", "Remote Desktop · Viewer")]:
            viewer.terminate()
            viewer.wait(timeout=10)
            viewer = subprocess.Popen([binaries / "wRDViewer"],
                                      env=dict(env, LANGUAGE=languages))
            frame(viewer, expected)
    finally:
        for process in (viewer, host):
            process.terminate()
            process.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, type=Path)
    args = parser.parse_args()
    Atspi.init()
    with tempfile.TemporaryDirectory() as directory:
        run(args.bin.resolve(), Path(directory))
    print("PASS native language selection, persistence, session continuity and cancellation")
