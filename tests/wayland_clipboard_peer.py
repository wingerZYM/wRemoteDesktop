"""Native GTK editor used on the dedicated Wayland Host acceptance desktop."""
import hashlib
import json
import sys

from gi.repository import Gdk, GLib, Gtk


def run(*, wayland):
    window = Gtk.Window(title="Linux 剪贴板验收")
    if wayland:
        window.fullscreen()
    editor = Gtk.TextView()
    window.add(editor)
    destination = editor.get_buffer()
    selection = Gtk.Clipboard.get(Gdk.SELECTION_CLIPBOARD)

    def pasted(buffer, unused):
        text = buffer.get_text(*buffer.get_bounds(), True)
        print("PASTE", hashlib.sha256(text.encode()).hexdigest(), flush=True)

    destination.connect("paste-done", pasted)
    editor.connect("button-press-event",
                   lambda *_: print("EDITOR_CLICK", flush=True))
    window.show_all()
    window.present()
    editor.grab_focus()

    def ready():
        state = window.get_window().get_state()
        if wayland and not (window.is_active() and state & Gdk.WindowState.FULLSCREEN):
            return True
        print("EDITOR_READY", flush=True)
        return False

    def command(source, condition):
        line = source.readline()
        if not line:
            Gtk.main_quit()
            return False
        request = json.loads(line)
        if request["op"] == "copy":
            # Keep the source selection independent of the paste destination.
            buffer = Gtk.TextBuffer()
            buffer.set_text(request["text"])
            buffer.select_range(*buffer.get_bounds())
            buffer.copy_clipboard(selection)
            print("COPIED", flush=True)
        elif request["op"] == "paste":
            destination.set_text("")
            destination.paste_clipboard(selection, None, True)
        elif request["op"] == "digest":
            value = selection.wait_for_text()
            digest = hashlib.sha256(value.encode()).hexdigest() if value is not None else "EMPTY"
            print("DIGEST", digest, flush=True)
        elif request["op"] == "done":
            Gtk.main_quit()
            return False
        else:
            raise ValueError("Unknown editor command")
        return True

    GLib.timeout_add(100, ready)
    GLib.io_add_watch(sys.stdin, GLib.IO_IN | GLib.IO_HUP, command)
    Gtk.main()
    window.destroy()
