"""Linux half of the Host acceptance test. Run on a dedicated desktop."""
from pathlib import Path
import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
gi.require_version("Atspi", "2.0")
from gi.repository import Atspi, Gdk, GLib, Gtk
from verify_linux_shell import descendants, wait, window


def emit(message):
    print(message, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path)
    parser.add_argument("--wayland", action="store_true",
                        help="Test a single-output native Wayland desktop at scale 1")
    args = parser.parse_args()
    host = args.host.resolve(strict=True)
    backend = "wayland" if args.wayland else "x11"
    if os.environ.get("XDG_SESSION_TYPE") != backend:
        raise RuntimeError("Run this test on a dedicated " + backend + " desktop")
    if args.wayland:
        display = Gdk.Display.get_default()
        if not display or display.__gtype__.name != "GdkWaylandDisplay" or os.getenv("DISPLAY"):
            raise RuntimeError("Expected native Wayland with DISPLAY unset")
        if display.get_n_monitors() != 1 or display.get_monitor(0).get_scale_factor() != 1:
            raise RuntimeError("The coordinate probe requires one output at scale 1")
    version = subprocess.check_output([host, "--version"], text=True).split()[1]
    profile = input().strip()
    with tempfile.TemporaryDirectory(prefix="wrd-linux-host-") as temp:
        config = Path(temp) / "signaling.conf"
        config.write_text(profile + "\n", encoding="ascii")
        error_log = Path(temp) / "errors"
        with error_log.open("wb") as errors:
            app = subprocess.Popen([host, "--signaling-config=" + str(config)],
                                   stdin=subprocess.DEVNULL, stderr=errors)
        try:
            root = wait(lambda: window(app, "远程桌面 · 被控端 v" + version,
                                       with_chromium=True), "No Linux Host window")
            def invitation():
                for node in descendants(root):
                    if node.get_role() == Atspi.Role.TEXT:
                        code = Atspi.Text.get_text(node, 0, -1)
                        if re.fullmatch(r"[0-9]{4}( [0-9]{4}){2}", code):
                            return code.replace(" ", "")
                        if re.fullmatch(r"[0-9]{12}", code):
                            return code
                return None
            emit("CODE " + wait(invitation, "Host did not publish a code"))
            duplicate = subprocess.run([host, "--host-session"], capture_output=True, text=True, timeout=5)
            assert duplicate.returncode and "DISPLAY_BUSY" in duplicate.stdout
            children = Path(f"/proc/{app.pid}/task/{app.pid}/children")
            session_pid = int(children.read_text().strip())
            def prompt_visible():
                for a in descendants_for_pid(session_pid):
                    if (a.get_role() == Atspi.Role.PUSH_BUTTON and a.get_name() == "允许共享"
                            and a.get_state_set().contains(Atspi.StateType.SHOWING)):
                        return True
                return False
            try:
                wait(prompt_visible, "Linux confirmation dialog not visible")
            except RuntimeError:
                labels = [n.get_name() for n in descendants(root) if n.get_role() == Atspi.Role.LABEL]
                roles = [a.get_role_name() for a in descendants_for_pid(session_pid)]
                print("Host status:", labels, "session controls:", roles, file=sys.stderr)
                raise
            emit("PROMPT native Linux dialog visible")
            mode = input().strip()
            if mode == "clipboard":
                from wayland_clipboard_peer import run
                run(wayland=args.wayland)
                wait(lambda: not Path(f"/proc/{session_pid}").exists(), "Session still running")
                emit("IDLE Linux session exited")
                return
            if mode == "conversation":
                from linux_host_chat_peer import run
                run(root, session_pid, temp, wayland=args.wayland)
                wait(lambda: not Path(f"/proc/{session_pid}").exists(), "Session still running")
                emit("IDLE Linux session exited")
                return
            if mode not in ("input", "withdraw", "decline", "timeout"):
                raise ValueError("Unknown test command")
            if mode != "input":
                if mode == "decline":
                    reject = next(node for node in descendants_for_pid(session_pid)
                                  if node.get_role() == Atspi.Role.PUSH_BUTTON and node.get_name() == "取消")
                    assert reject.do_action(0)
                deadline = time.monotonic() + (75 if mode == "timeout" else 25)
                while Path(f"/proc/{session_pid}").exists():
                    if time.monotonic() >= deadline:
                        raise RuntimeError("Linux session did not exit")
                    time.sleep(0.1)
                emit("IDLE Linux session exited")
                return

            # Only the remote Viewer generates clicks and key events. The test
            # client reports what its own GTK widgets actually received.
            probe = Gtk.Window(title=backend + " 键鼠验收")
            probe.set_default_size(340, 130)
            if args.wayland:
                probe.fullscreen()
            else:
                probe.move(160, 160)
            box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
            probe.add(box)
            button = Gtk.Button(label="点击验证")
            entry = Gtk.Entry()
            entry.set_placeholder_text("在 Windows Viewer 中输入")
            box.pack_start(button, True, True, 0)
            box.pack_start(entry, True, True, 0)
            button.connect("clicked", lambda *args: emit("CLICKED Linux GTK button"))
            entry.connect("changed", lambda widget: emit("TYPED " + widget.get_text())
                          if widget.get_text() == "wrd42" else None)
            probe.show_all()
            probe.present()
            def points():
                # Each GTK widget may share its parent's GdkWindow.
                if args.wayland:
                    # Compositors hide toplevel positions. Use an acknowledged
                    # fullscreen surface on the only output as the origin.
                    if not probe.get_window().get_state() & Gdk.WindowState.FULLSCREEN:
                        return True
                    x, y = 0, 0
                else:
                    origin = probe.get_window().get_origin()
                    x, y = origin.x, origin.y
                coords = []
                for widget in (button, entry):
                    point = widget.translate_coordinates(probe, widget.get_allocated_width() // 2,
                                                         widget.get_allocated_height() // 2)
                    coords.extend((x + point[0], y + point[1]))
                emit("POINTS " + " ".join(map(str, coords)))
                return False
            GLib.timeout_add(350, points)
            def ended():
                if not Path(f"/proc/{session_pid}").exists():
                    Gtk.main_quit()
                    return False
                return True
            GLib.timeout_add(100, ended)
            def peer_closed(source, condition):
                Gtk.main_quit()
                return False
            GLib.io_add_watch(sys.stdin, GLib.PRIORITY_DEFAULT, GLib.IO_HUP | GLib.IO_ERR,
                              peer_closed)
            Gtk.main()
            probe.destroy()
            wait(lambda: not Path(f"/proc/{session_pid}").exists(), "Session still running")
            emit("IDLE Linux session exited")
        finally:
            app.terminate()
            app.wait(timeout=10)
            for line in error_log.read_text(errors="replace").splitlines():
                if (":FATAL:" in line or "Check failed:" in line or "Gtk-ERROR" in line
                        or "Wayland portal:" in line or "PipeWire" in line):
                    print(line[:400], file=sys.stderr)


def descendants_for_pid(pid):
    desktop = Atspi.get_desktop(0)
    for i in range(desktop.get_child_count()):
        app = desktop.get_child_at_index(i)
        try:
            if app.get_process_id() == pid:
                yield from descendants(app)
        except GLib.Error:
            continue


if __name__ == "__main__":
    main()
