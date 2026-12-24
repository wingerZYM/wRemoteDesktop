"""GTK application and real Viewer sharing a private Xvfb display for the integration test."""
import hashlib
import json
import os
import subprocess
import sys
import threading

# PyGObject may initialize GTK while importing the repository.
os.environ["GDK_BACKEND"] = "x11"
import gi
gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
gi.require_version("GdkPixbuf", "2.0")
from gi.repository import Gdk, GdkPixbuf, GLib, Gtk


class ClipboardProbe:
    """Provide text lazily so unexpected X11 reads are observable locally."""

    def __init__(self):
        self.reads = 0
        self.owner = Gtk.Invisible()
        self.owner.realize()
        self.owner.connect("selection-get", self._provide)
        for name in ("UTF8_STRING", "STRING", "TEXT", "text/plain;charset=utf-8"):
            Gtk.selection_add_target(self.owner, Gdk.SELECTION_CLIPBOARD,
                                     Gdk.Atom.intern(name, False), 0)

    def copy(self, text):
        self.text = text
        self.reads = 0
        if not Gtk.selection_owner_set(self.owner, Gdk.SELECTION_CLIPBOARD, Gdk.CURRENT_TIME):
            raise RuntimeError("Cannot acquire the test clipboard")

    def _provide(self, widget, data, info, timestamp):
        self.reads += 1
        data.set_text(self.text, -1)


def main():
    Gtk.init([])
    if Gdk.Display.get_default().get_name() != os.environ["DISPLAY"]:
        raise RuntimeError("Test application is outside the private Xvfb display")
    clipboard = Gtk.Clipboard.get(Gdk.SELECTION_CLIPBOARD)
    clipboard.set_text("Viewer before connection", -1)
    probe = ClipboardProbe()
    invite = sys.stdin.buffer.readline(515)
    if len(invite.strip()) != 12 or not invite.strip().isdigit():
        return 2
    viewer = subprocess.Popen([sys.argv[1], "--desktop-session", "--role=viewer", "--clipboard-diagnostics",
                               f"--signaling-config={sys.argv[2]}"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    viewer.stdin.write(invite)
    viewer.stdin.close()
    del invite
    loop = GLib.MainLoop()

    def states():
        for raw in viewer.stdout:
            state = raw.decode("ascii").strip()
            if state.startswith("CLIPBOARD_"):
                print(state, file=sys.stderr, flush=True)
            if state in ("CONNECTED", "CONNECTION_FAILED") or state.startswith("FIRST_FRAME "):
                print(state, flush=True)
        print("VIEWER_EXIT", viewer.wait(), flush=True)

    def command(source, condition):
        line = source.readline()
        if not line:
            loop.quit()
            return False
        request = json.loads(line)
        op = request["op"]
        if op == "copy":
            clipboard.set_text(request["text"], -1)
        elif op == "probe":
            probe.copy(request["text"])
        elif op == "reads":
            print("ACK reads", probe.reads, flush=True)
            return True
        elif op == "image":
            pixel = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, 1, 1)
            pixel.fill(0x101010ff)
            clipboard.set_image(pixel)
        elif op == "digest":
            value = clipboard.wait_for_text()
            result = hashlib.sha256(value.encode()).hexdigest() if value is not None else "EMPTY"
            print("DIGEST", result, flush=True)
            return True
        else:
            raise ValueError("Unknown test command")
        print("ACK", flush=True)
        return True

    threading.Thread(target=states, daemon=True).start()
    GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, command)
    try:
        loop.run()
    finally:
        if viewer.poll() is None:
            viewer.terminate()
        viewer.wait(timeout=10)
    return 0


if __name__ == "__main__":
    sys.exit(main())
