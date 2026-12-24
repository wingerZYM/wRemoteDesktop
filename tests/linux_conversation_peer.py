"""Drive the GTK Viewer on its private X display during live conversation tests."""
import ctypes
import json
import os
from pathlib import Path
from ctypes import byref, POINTER, c_void_p, c_ulong, c_int, c_uint
import subprocess
import sys
import threading
import time

from verify_linux_shell import Atspi, GLib, conversation_text, descendants, wait, window
from linux_file_picker import chooser


class Keyboard:

    def __init__(self):
        self.x = ctypes.CDLL("libX11.so.6")
        self.xt = ctypes.CDLL("libXtst.so.6")
        self.x.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self.x.XOpenDisplay.restype = ctypes.c_void_p
        self.display = self.x.XOpenDisplay(None)
        assert self.display
        self.x.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        self.x.XStringToKeysym.argtypes = [ctypes.c_char_p]
        self.xt.XTestFakeKeyEvent.argtypes = [
            ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong
        ]
        self.x.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.x.XSetInputFocus.argtypes = [
            ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong
        ]

        lib = self.x
        lib.XDefaultRootWindow.argtypes = [c_void_p]
        lib.XDefaultRootWindow.restype = c_ulong
        lib.XQueryTree.argtypes = [
            c_void_p, c_ulong,
            POINTER(c_ulong),
            POINTER(c_ulong),
            POINTER(POINTER(c_ulong)),
            POINTER(c_uint)
        ]
        lib.XInternAtom.argtypes = [c_void_p, ctypes.c_char_p, c_int]
        lib.XInternAtom.restype = c_ulong
        lib.XGetWindowProperty.argtypes = [
            c_void_p, c_ulong, c_ulong, ctypes.c_long, ctypes.c_long, c_int, c_ulong,
            POINTER(c_ulong),
            POINTER(c_int),
            POINTER(c_ulong),
            POINTER(c_ulong),
            POINTER(c_void_p)
        ]
        lib.XFree.argtypes = [c_void_p]

    def focus(self, title):
        # This test runs on a dedicated Xvfb display without a window manager.
        lib = self.x

        def find():
            root, parent, count = c_ulong(), c_ulong(), c_uint()
            children = POINTER(c_ulong)()
            lib.XQueryTree(self.display, lib.XDefaultRootWindow(self.display), byref(root),
                           byref(parent), byref(children), byref(count))
            try:
                for wid in children[:count.value]:
                    actual, fmt, size = c_ulong(), c_int(), c_ulong()
                    remaining, data = c_ulong(), c_void_p()
                    lib.XGetWindowProperty(self.display, wid,
                                           lib.XInternAtom(self.display, b'_NET_WM_NAME', 0), 0,
                                           256, 0, 0, byref(actual), byref(fmt), byref(size),
                                           byref(remaining), byref(data))
                    if data:
                        try:
                            if ctypes.string_at(data, size.value).decode('utf8') == title:
                                return wid
                        finally:
                            lib.XFree(data)
            finally:
                if children:
                    lib.XFree(children)

        wid = wait(find, 'No X window with title ' + title)
        lib.XSetInputFocus(self.display, wid, 2, 0)
        lib.XSync(self.display, 0)

    def key(self, *names):
        codes = [
            self.x.XKeysymToKeycode(self.display, self.x.XStringToKeysym(n.encode())) for n in names
        ]
        assert all(codes)
        for down, seq in ((1, codes), (0, reversed(codes))):
            for code in seq:
                self.xt.XTestFakeKeyEvent(self.display, code, down, 0)
        self.x.XSync(self.display, 0)
        time.sleep(.08)


def pick_file(viewer, keys, title, path, sending):
    picker = wait(lambda: chooser(viewer, title), 'No GTK chooser')
    keys.focus(title)
    if sending:
        keys.key('Control_L', 'l')

    def path_edit():
        # Ctrl+L replaces the file list while AT-SPI is walking its children.
        try:
            return next((n for n in descendants(picker)
                         if n.get_state_set().contains(Atspi.StateType.EDITABLE)
                         and n.get_state_set().contains(Atspi.StateType.SHOWING)
                         and (not sending or n.get_state_set().contains(Atspi.StateType.FOCUSED))), None)
        except GLib.Error:
            return None

    entry = wait(path_edit, 'No chooser location entry')
    entry.grab_focus()
    assert entry.set_text_contents(path)
    wait(lambda: Atspi.Text.get_text(entry, 0, -1) == path, 'Filename was not entered')
    # GTK resolves the location asynchronously before enabling the response.
    time.sleep(.7)
    keys.key('Return')
    time.sleep(1)
    if chooser(viewer, title):
        label = '发送' if sending else '接收并保存'
        def response_button():
            return next((n for n in descendants(picker)
                         if n.get_role() == Atspi.Role.PUSH_BUTTON and n.get_name() == label
                         and n.get_state_set().contains(Atspi.StateType.SENSITIVE)), None)
        response = wait(response_button, 'No chooser response')
        assert response.do_action(0)
    wait(lambda: not chooser(viewer, title), 'Chooser stayed open')


def main(binary, profile, *, monitor=False):
    env = dict(os.environ, GDK_BACKEND='x11', GTK_IM_MODULE='simple')
    viewer = subprocess.Popen([binary, '--desktop-session', '--role=viewer', '--signaling-config=' + profile],
                              stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE,
                              env=env)
    try:
        viewer.stdin.write(sys.stdin.buffer.readline())
        viewer.stdin.close()

        if monitor:
            print("VIEWER_PID", viewer.pid, flush=True)

        def status():
            for line in viewer.stdout:
                if line.startswith((b'UPLOAD_', b'CONNECTION_FAILED')):
                    print(line.decode().strip(), file=sys.stderr, flush=True)
                if monitor and line.startswith(b'DIAG ') and b'peer_age_ms' in line:
                    print('PEER_READY', flush=True)
                    if float(json.loads(line[5:]).get('paint_fps', 0)) > 0:
                        print('PAINT', flush=True)
                if monitor and line.startswith((b'ICE_SELECTED ', b'VIDEO_LIMIT ', b'VIDEO_SENDER_LIMIT ')):
                    print(line.decode().strip(), flush=True)
                if line.startswith(b'FIRST_FRAME '):
                    print(line.decode().strip(), flush=True)

        threading.Thread(target=status, daemon=True).start()
        Atspi.init()
        keys = Keyboard()
        version = subprocess.check_output([binary, '--version']).decode().split()[-1]
        title = '远程桌面 · v' + version
        root = wait(lambda: window(viewer, title, with_chromium=True), 'No GTK Viewer')
        title = root.get_name()

        def find(predicate):
            panel = window(viewer, "会话沟通")
            for top in (panel, root):
                if top:
                    node = next((n for n in descendants(top) if predicate(n)), None)
                    if node:
                        return node
            return None

        def activate(name):
            def available(n):
                states = n.get_state_set()
                return (n.get_role() in (Atspi.Role.MENU_ITEM, Atspi.Role.PUSH_BUTTON)
                        and (n.get_name() or "").startswith(name)
                        and states.contains(Atspi.StateType.SHOWING)
                        and states.contains(Atspi.StateType.SENSITIVE))
            node = wait(lambda: find(available), name)
            assert node.do_action(0), name

        def editable():
            return find(lambda n: n.get_name() == '聊天输入'
                        and n.get_state_set().contains(Atspi.StateType.SHOWING))

        def history_has(text):
            history = find(lambda n: n.get_name() == '会话记录')
            return text in conversation_text(history)

        def open_panel():
            if not editable():
                activate('会话沟通')
            return wait(editable, 'No chat edit')

        for line in sys.stdin.buffer:
            req = json.loads(line)
            op = req['op']
            if monitor and op in ('disconnect', 'wait_exit'):
                # Reap the actual Viewer before acknowledging. In particular,
                # closing the wrapper's stdin would otherwise terminate a live peer.
                if op == 'disconnect':
                    activate('断开连接')
                if viewer.wait(timeout=20) != 0:
                    raise RuntimeError("Viewer exited abnormally")
            elif monitor and op == 'file_button':
                open_panel()
                button = wait(lambda: find(lambda n: n.get_role() == Atspi.Role.PUSH_BUTTON
                                            and n.get_name() == "发送文件…"), "Missing file action")
                assert button.get_state_set().contains(Atspi.StateType.SENSITIVE) == req['enabled']
                if req.get('try_disabled'):
                    assert not req['enabled']
                    button.do_action(0)
                    time.sleep(.4)
                    assert not chooser(viewer, '选择要发送的单个文件')
                    assert not history_has('选择文件中')
            elif monitor and op == 'withdraw':
                activate('取消传输')
                wait(lambda: history_has('已取消'), 'Viewer did not withdraw the file')
            elif op == 'canvas_key':
                keys.focus(title)
                keys.key('F8')
            elif op == 'panel_key':
                entry = open_panel()
                keys.focus('会话沟通')
                entry.grab_focus()
                keys.key('F8')
            elif op == 'send':
                entry = open_panel()
                keys.focus('会话沟通')
                entry.grab_focus()
                keys.key('Control_L', 'Shift_L', 'u')
                for char in '4e2d':
                    keys.key(char)
                keys.key('Return')
                wait(lambda: Atspi.Text.get_text(entry, 0, -1) == '中',
                     'IME candidate committed without sending')
                assert entry.set_text_contents(req['text'])
                keys.key('Return')
                # A previous receipt must never satisfy the next send.
                def delivered():
                    history = find(lambda n: n.get_name() == '会话记录')
                    if not history:
                        return False
                    labels = [n for n in descendants(history) if n.get_role() == Atspi.Role.LABEL]
                    text = '\n'.join(Atspi.Text.get_text(n, 0, -1) for n in labels)
                    if text.count('已送达') != req.get('sequence', 1) or req['text'] not in text:
                        return False
                    if monitor:
                        for label in labels:
                            label.clear_cache()
                        return conversation_text(history).count('已送达') == req['sequence']
                    return True
                wait(delivered, 'No text receipt')
            elif op == 'received':
                deadline = time.monotonic() + 180
                while not history_has(req['text']):
                    if time.monotonic() > deadline:
                        raise RuntimeError('No Host message')
                    time.sleep(.15)
            elif op in ('offer', 'accept'):
                open_panel()
                activate('发送文件…' if op == 'offer' else '选择保存位置…')
                picker_title = '选择要发送的单个文件' if op == 'offer' else '接收文件 · 请选择一个新文件名'
                path = Path(req['path'])
                if op == 'offer' and not path.is_file():
                    raise RuntimeError("Missing source file")
                pick_file(viewer, keys, picker_title, str(path), op == 'offer')
                if op == 'offer':
                    expected = f"{path.name}\n{path.stat().st_size} 字节"
                    wait(lambda: history_has(expected), "Selected file was not offered by GTK Viewer")
            elif op == 'receipt':
                wait(lambda: history_has('对方已保存'), 'No disk receipt')
            else:
                raise ValueError(op)
            print('ACK', op, flush=True)
    finally:
        if viewer.poll() is None:
            viewer.terminate()
        viewer.wait(timeout=10)


if __name__ == '__main__':
    main(*sys.argv[1:])
