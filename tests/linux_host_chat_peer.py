"""Linux-side observations for the Windows Viewer/Linux Host conversation test."""
import ctypes
from ctypes import c_int, c_long, c_uint, c_ulong, c_void_p
import hashlib
import json
from pathlib import Path
from types import SimpleNamespace
import time

from gi.repository import Atspi, Gdk, GLib, Gtk
from linux_conversation_peer import Keyboard
from linux_file_picker import chooser
from verify_linux_shell import conversation_text, descendants


def wait_for(read, message, timeout=180):
    deadline = time.monotonic() + timeout
    last_error = None
    while time.monotonic() < deadline:
        # AT-SPI objects may disappear as a native chooser is replaced by
        # the confirmation window. Re-enumerate the live tree on the next poll.
        try:
            result = read()
        except GLib.Error as error:
            result, last_error = None, error
        if result:
            return result
        time.sleep(0.1)
    raise RuntimeError(message) from last_error


class F8Probe:
    """Grab only F8 on the isolated X server. Count presses delivered there."""
    def __init__(self):
        self.keys = Keyboard()
        lib, display = self.keys.x, self.keys.display
        lib.XGrabKey.argtypes = [c_void_p, c_int, c_uint, c_ulong, c_int, c_int, c_int]
        lib.XCheckTypedEvent.argtypes = [c_void_p, c_int, c_void_p]
        self.code = lib.XKeysymToKeycode(display, lib.XStringToKeysym(b"F8"))
        lib.XGrabKey(display, self.code, 1 << 15, lib.XDefaultRootWindow(display), 0, 1, 1)
        lib.XSync(display, 0)

    def close(self):
        # Release the passive grab before another round reuses this display.
        self.keys.x.XCloseDisplay.argtypes = [c_void_p]
        self.keys.x.XCloseDisplay(self.keys.display)

    def presses(self):
        lib, display = self.keys.x, self.keys.display
        event = (c_long * 24)()
        lib.XSync(display, 0)
        count = 0
        while lib.XCheckTypedEvent(display, 2, ctypes.byref(event)):
            count += 1
        return count


class WaylandF8Probe:
    """Count actual key events in a focused native Wayland test surface."""
    def __init__(self):
        self.count = 0
        self.window = Gtk.Window(title="远程画面按键验证")
        self.window.add(Gtk.Label(label="从 Windows Viewer 发送 F8"))
        def key(widget, event):
            if event.keyval == Gdk.KEY_F8:
                self.count += 1
            return False
        self.window.connect("key-press-event", key)

    def show(self):
        self.window.show_all()
        self.window.present()
        self.presses()

    def presses(self):
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        count, self.count = self.count, 0
        return count


def visible(node):
    return node.get_state_set().contains(Atspi.StateType.SHOWING)


def control(nodes, title):
    return next((node for node in nodes if node.get_name() == title and visible(node)), None)


def text(node):
    return Atspi.Text.get_text(node, 0, -1) if node else ""


def run(root, session_pid, directory, wayland=False):
    from linux_host_x11_peer import descendants_for_pid, emit

    probe = WaylandF8Probe() if wayland else F8Probe()
    session = SimpleNamespace(pid=session_pid)
    destination = Path(directory) / "客户收到.bin"
    source = Path(directory) / "客户样本.bin"
    source.write_bytes(hashlib.shake_256(b"host fixture").digest(731033))

    def field(name):
        return control(descendants_for_pid(session_pid), name)

    def fill_path(sending):
        title = "选择要发送的单个文件" if sending else "接收文件 · 请选择一个新文件名"
        picker = wait_for(lambda: chooser(session, title), "Host chooser did not open")
        if sending and not wayland:
            # GTK open pickers initially display a file list. Reveal the editable
            # location using the isolated display, leaving confirmation to the user.
            probe.keys.key("Control_L", "l")

        def location():
            return next((n for n in descendants(picker) if visible(n)
                         and n.get_role() == Atspi.Role.TEXT
                         and n.get_state_set().contains(Atspi.StateType.EDITABLE)
                         and (not sending or n.get_state_set().contains(Atspi.StateType.FOCUSED))), None)

        if sending and wayland:
            emit("LOCATION press Ctrl+L in the Host picker")
        entry = wait_for(location, "Host chooser filename entry missing", 160)
        path = str(source if sending else destination)
        assert entry.set_text_contents(path)
        wait_for(lambda: text(entry) == path, "Could not prefill test path", 10)
        if wayland:
            label = "发送" if sending else "接收并保存"
            action = wait_for(lambda: control(descendants(picker), label),
                              "No chooser primary button", 10)
            # Wayland hides global origins. On the single scale-1 test output
            # a maximized chooser fills the output, so window coords suffice.
            def point():
                bounds = picker.get_extents(Atspi.CoordType.WINDOW)
                display = Gdk.Display.get_default().get_monitor(0).get_geometry()
                if (bounds.width, bounds.height) != (display.width, display.height):
                    return None
                rect = action.get_extents(Atspi.CoordType.WINDOW)
                if (not action.get_state_set().contains(Atspi.StateType.SENSITIVE) or
                        rect.width <= 0 or rect.height <= 0):
                    return None
                return (display.width, display.height, rect.x + rect.width // 2,
                        rect.y + rect.height // 2)
            if not point():
                bounds = picker.get_extents(Atspi.CoordType.WINDOW)
                print(f"Waiting for maximized sensitive chooser ({bounds.width}x{bounds.height})",
                      file=sys.stderr, flush=True)
            coords = wait_for(point, "Maximize the chooser on the single scale-1 output", 90)
            emit("PICK_POINT " + " ".join(map(str, coords)))
        emit("PICK_READY " + ("send" if sending else "save"))

    emit("CHAT_TEST_READY")
    import sys
    for line in sys.stdin:
        request = json.loads(line)
        op = request["op"]
        if op == "probe":
            if wayland:
                probe.show()
            emit("PROBE_READY")
        elif op == "f8":
            emit("F8 " + str(probe.presses()))
        elif op == "incoming":
            if wayland:
                probe.window.destroy()
                probe.presses()
            wait_for(lambda: field("聊天输入"), "Incoming message did not open the Host panel")
            emit("HOST_OPEN")
        elif op == "reply":
            wait_for(lambda: request["message"] in conversation_text(field("会话记录")), "Missing Viewer text at Host")
            edit = wait_for(lambda: field("聊天输入"), "No Host chat edit")
            assert edit.set_text_contents(request["reply"])
            emit("HOST_REPLY")
            wait_for(lambda: "已送达" in conversation_text(field("会话记录")), "Host send receipt missing")
            emit("TEXT_OK")
        elif op == "receive":
            wait_for(lambda: "客服样本.bin\n512017 字节" in conversation_text(field("会话记录")) and
                     field("选择保存位置…"), "Wrong or missing file offer at Linux")
            emit("HOST_ACCEPT")
            fill_path(False)
            if wayland:
                # Windows exercises the real chooser. The user acts only after
                # this peer confirms that the attempted remote click was inert.
                assert input().strip() == "check-picker"
                assert chooser(session, "接收文件 · 请选择一个新文件名") and not destination.exists()
                assert not field("本机文件确认")
                emit("PICK_BLOCKED save")
                wait_for(lambda: field("本机文件确认"), "Missing local review")
                emit("REVIEW_READY save")
                assert input().strip() == "check-review"
                assert field("本机文件确认") and not destination.exists()
                emit("REVIEW_BLOCKED save")
            wait_for(lambda: destination.exists(), "Missing Linux destination")
            data = destination.read_bytes()
            assert data == hashlib.shake_256(b"viewer fixture").digest(512017)
            emit("SAVED " + hashlib.sha256(data).hexdigest())
        elif op == "offer":
            wait_for(lambda: (button := field("发送文件…")) and
                     button.get_state_set().contains(Atspi.StateType.SENSITIVE),
                     "Host file send unavailable")
            emit("HOST_OFFER")
            fill_path(True)
            if wayland:
                assert input().strip() == "check-picker"
                assert chooser(session, "选择要发送的单个文件") and not field("本机文件确认")
                emit("PICK_BLOCKED send")
                wait_for(lambda: field("本机文件确认"), "Missing local review")
                emit("REVIEW_READY send")
                assert input().strip() == "check-review"
                assert field("本机文件确认") and "客户样本.bin\n731033 字节" not in conversation_text(field("会话记录"))
                emit("REVIEW_BLOCKED send")
            wait_for(lambda: "客户样本.bin\n731033 字节" in conversation_text(field("会话记录")),
                     "Host did not offer the chosen file")
            emit("OFFERED " + hashlib.sha256(source.read_bytes()).hexdigest())
        elif op == "receipt":
            wait_for(lambda: "对方已保存" in conversation_text(field("会话记录")), "No Host disk receipt")
            emit("RECEIPT")
        elif op == "done":
            return
        else:
            raise ValueError(op)
