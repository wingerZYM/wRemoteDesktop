"""Verify production clients after the Host user approves sharing and file choices."""
import argparse
from contextlib import ExitStack
import ctypes
from ctypes import wintypes as win
import hashlib
import json
from pathlib import Path
import queue
import subprocess
import tempfile
import threading
import time

from signaling_fixture import broker, wsl_path
from verify_apps import awaiting_host_consent, user, callback, wait, value, paste_text, support_code, window
from session_file_checks import class_name, owned_picker, set_picker_path, host_session_pid

MESSAGE = "客服中文：请查看日志。\n第二行🙂"
REPLY = "客户中文：已经收到。"
user.FindWindowExW.argtypes = [win.HWND, win.HWND, win.LPCWSTR, win.LPCWSTR]
user.FindWindowExW.restype = win.HWND
user.GetWindow.argtypes = [win.HWND, win.UINT]
user.GetWindow.restype = win.HWND
user.GetParent.argtypes = [win.HWND]
user.GetParent.restype = win.HWND
user.IsWindowVisible.argtypes = [win.HWND]
user.SetForegroundWindow.argtypes = [win.HWND]
user.SetFocus.argtypes = [win.HWND]
user.GetForegroundWindow.restype = win.HWND
user.GetMenu.argtypes = [win.HWND]
user.GetMenu.restype = win.HMENU
user.GetMenuState.argtypes = [win.HMENU, win.UINT, win.UINT]
user.GetMenuState.restype = win.UINT


class GuiThreadInfo(ctypes.Structure):
    _fields_ = [("size", win.DWORD), ("flags", win.DWORD), ("active", win.HWND),
                ("focus", win.HWND), ("capture", win.HWND), ("menu", win.HWND),
                ("move", win.HWND), ("caret", win.HWND), ("rect", win.RECT)]


def own(pid, cls, visible=True):
    found = []

    @callback
    def visit(h, unused):
        proc = win.DWORD()
        user.GetWindowThreadProcessId(h, ctypes.byref(proc))
        if proc.value == pid and class_name(h) == cls and (not visible or user.IsWindowVisible(h)):
            found.append(h)
        return True

    user.EnumWindows(visit, 0)
    return next(iter(found), None)


def line_reader(proc):
    lines = queue.Queue()

    def read():
        for line in proc.stdout:
            result = line.decode('utf8').strip()
            if result.startswith('UPLOAD_'):
                print(result, flush=True)
            lines.put(result)
        lines.put(None)

    threading.Thread(target=read, daemon=True).start()

    def expect(prefix, seconds=90):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                result = lines.get(timeout=max(.1, end - time.monotonic()))
            except queue.Empty:
                break
            if result is None:
                raise RuntimeError('Application exited before ' + prefix)
            if result.startswith(prefix):
                return result
        raise RuntimeError('Missing ' + prefix)

    return expect


def chooser(pid, path, manual):

    def picker():
        owner = own(pid, "wRDFileUpload", False)
        dialogs = owned_picker(owner) if owner else []
        return dialogs[0] if len(dialogs) == 1 else None

    dialog = wait(picker, "No native picker", 240)
    set_picker_path(dialog, path)
    if manual:
        print("LOCAL_CONFIRM", path.name, flush=True)
    else:
        user.PostMessageW(dialog, 0x0111, 1, user.GetDlgItem(dialog, 1))
    wait(lambda: not picker(), "Picker remained open", 240)


def click(h, id):
    control = user.GetDlgItem(h, id)
    if not user.IsWindowEnabled(control):
        raise RuntimeError(f"Disabled control {id}")
    user.SendMessageW(control, 0x00f5, 0, 0)


class WindowsViewer:

    def __init__(self, proc, expect, root):
        self.proc, self.root = proc, root
        print(expect("FIRST_FRAME "), flush=True)
        self.video = wait(lambda: own(proc.pid, "ChromiumRemoteDesktopViewer"), "No Viewer")
        self.panel = wait(lambda: own(proc.pid, "wRDConversation", False), "No panel")
        assert user.GetWindow(self.panel, 4) == self.video  # GW_OWNER
        wait(lambda: user.GetMenuState(user.GetMenu(self.video), 702, 0) != 0xffffffff,
             "No chat menu")

    def canvas_key(self):
        # The Host consent window and Viewer share the interactive Windows
        # desktop in this test. Give the Viewer's video the actual input focus.
        current = ctypes.windll.kernel32.GetCurrentThreadId()
        viewer_thread = user.GetWindowThreadProcessId(self.video, None)
        foreground = user.GetWindowThreadProcessId(user.GetForegroundWindow(), None)
        threads = {viewer_thread, foreground} - {0, current}
        for thread in threads:
            user.AttachThreadInput(current, thread, True)
        try:
            user.SetForegroundWindow(self.video)
            user.SetFocus(self.video)
        finally:
            for thread in threads:
                user.AttachThreadInput(current, thread, False)
        self.f8(self.video)

    def f8(self, hwnd):
        user.PostMessageW(hwnd, 0x100, 0x77, 0x00420001)
        user.PostMessageW(hwnd, 0x101, 0x77, 0xc0420001)

    def panel_key(self):
        rect = win.RECT()
        assert user.GetClientRect(self.video, ctypes.byref(rect))
        expected_size = (rect.right, rect.bottom)
        user.PostMessageW(self.video, 0x0111, 702, 0)
        wait(lambda: user.IsWindowVisible(self.panel), "Panel not opened")
        assert user.GetClientRect(self.video, ctypes.byref(rect))
        assert (rect.right, rect.bottom) == expected_size, "Chat resized the Viewer canvas"

        info = GuiThreadInfo()
        info.size = ctypes.sizeof(info)
        thread = user.GetWindowThreadProcessId(self.video, None)
        edit = user.GetDlgItem(self.panel, 2310)
        wait(lambda: user.GetGUIThreadInfo(thread, ctypes.byref(info)) and info.focus == edit,
             "Opening chat did not move keyboard focus to the input")
        self.f8(info.focus)
        # A queued toplevel keyboard message must also respect the new focus.
        self.f8(self.video)

    def send(self):
        edit = user.GetDlgItem(self.panel, 2310)
        paste_text(edit, MESSAGE.replace('\n', '\r\n'))
        user.PostMessageW(edit, 0x0100, 0x0d, 0x001c0001)
        user.PostMessageW(edit, 0x0101, 0x0d, 0xc01c0001)
        wait(lambda: "已送达" in value(self.panel, 2311), "No Viewer text receipt")

    def received(self):
        wait(lambda: REPLY in value(self.panel, 2311), "No Host reply in Viewer", 240)

    def offer(self, path):
        click(self.panel, 2313)
        chooser(self.proc.pid, path, False)

    def accept(self, path):
        wait(lambda: user.IsWindowVisible(user.GetDlgItem(user.GetDlgItem(self.panel, 2311), 2314)), "No file offer")
        click(user.GetDlgItem(self.panel, 2311), 2314)
        chooser(self.proc.pid, path, False)

    def saved(self):
        wait(lambda: "对方已保存" in value(self.panel, 2311), "No disk receipt")


class LinuxViewer:

    def __init__(self, proc, expect, root):
        self.proc, self.expect, self.root = proc, expect, root
        print(expect("FIRST_FRAME "), flush=True)

    def action(self, op, **kwargs):
        self.proc.stdin.write((json.dumps(dict(op=op, **kwargs)) + '\n').encode())
        self.proc.stdin.flush()
        self.expect("ACK " + op, 240)

    def canvas_key(self):
        self.action("canvas_key")

    def panel_key(self):
        self.action("panel_key")

    def send(self):
        self.action("send", text=MESSAGE)

    def received(self):
        self.action("received", text=REPLY)

    def offer(self, path):
        self.action("offer", path=wsl_path(path))

    def accept(self, path):
        self.action("accept", path=wsl_path(path.parent) + '/' + path.name)

    def saved(self):
        self.action("receipt")


def stop(p):
    if p.poll() is None:
        if p.stdin and not p.stdin.closed:
            p.stdin.close()
        try:
            p.wait(timeout=8)
        except subprocess.TimeoutExpired:
            p.terminate()
            p.wait(timeout=8)


def key_isolation(viewer):
    # The Windows Host receives remote input through SendInput. Observe F8 only.
    # The Windows Viewer posts to its own controls; XTest uses a private display.
    hotkey = 0x4123
    message = win.MSG()
    if not user.RegisterHotKey(None, hotkey, 0x4000, 0x77):
        raise ctypes.WinError(ctypes.get_last_error())

    def pressed():
        return user.PeekMessageW(ctypes.byref(message), None, 0x312, 0x312,
                                 1) and message.wParam == hotkey

    try:
        time.sleep(2.5)
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            viewer.canvas_key()
            time.sleep(.5)
            if pressed():
                break
        else:
            raise RuntimeError("Host did not receive the positive-control F8 from video")
        viewer.panel_key()
        until = time.monotonic() + 1
        while time.monotonic() < until:
            if pressed():
                raise RuntimeError("A chat F8 was injected at the Host")
            time.sleep(.025)
        print("PASS F8 received from canvas and isolated in chat", flush=True)
    finally:
        user.UnregisterHotKey(None, hotkey)


def verify(args):
    with ExitStack() as stack:
        root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        state = root / 'state'
        state.mkdir()
        profile = stack.enter_context(
            broker(args.signaling,
                   state,
                   options=('--listen-address=' + args.address,
                            '--advertise-host=' + args.address)))

        def launch(cmd):
            p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            stack.callback(stop, p)
            return p, line_reader(p)

        host = subprocess.Popen([args.host, '--role=host', f'--signaling-config={profile}'])
        stack.callback(stop, host)
        launcher = wait(lambda: window(host), "No Windows Host launcher")
        stack.callback(user.PostMessageW, launcher, 0x0010, 0, 0)
        code = wait(lambda: support_code(launcher), "No support code")
        session_pid = host_session_pid(launcher)
        if args.linux:
            cmd = [
                'wsl.exe', '-d', 'Ubuntu', '--exec', 'dbus-run-session', '--', 'xvfb-run', '-a',
                '/usr/bin/python3', '-B', '-u', args.linux_driver, args.linux,
                wsl_path(profile)
            ]
        else:
            cmd = [args.viewer, '--role=viewer', '--desktop-session', f'--signaling-config={profile}']
        peer, lines = launch(cmd)
        peer.stdin.write((code + '\n').encode())
        peer.stdin.flush()
        wait(lambda: awaiting_host_consent(status := value(launcher, 2105)) or "正在共享" in status,
             "Host did not receive a request for native sharing consent", 40)
        print('LOCAL_SHARE 请在 Windows 上点击共享', flush=True)
        v = (LinuxViewer if args.linux else WindowsViewer)(peer, lines, root)
        wait(lambda: value(launcher, 2108).startswith("会话沟通"), "No chat on the Host launcher")
        key_isolation(v)
        if not args.files_only:
            v.send()
        else:
            user.SetForegroundWindow(launcher)
            print("LOCAL_PANEL 请在 Host 主窗口点「会话沟通」", flush=True)
        panel = wait(lambda: own(session_pid, 'wRDConversation'), "Host panel did not open", 240)
        if not args.files_only:
            wait(lambda: MESSAGE in value(panel, 2311).replace("\r\n", "\n").replace("\r", "\n"), "No Chinese at Host")
            paste_text(user.GetDlgItem(panel, 2310), REPLY)
            user.SetForegroundWindow(panel)
            print("LOCAL_SEND_TEXT 请在「会话沟通」点击发送", flush=True)
            v.received()
            wait(lambda: "已送达" in value(panel, 2311), "No Host text receipt")
            print("PASS Chinese text and delivery acknowledgments in both directions", flush=True)
        if args.text_only:
            return
        source = root / '客服样本.bin'
        source.write_bytes(hashlib.shake_256(b'viewer fixture').digest(512017))
        saved = root / '客户收到.bin'
        v.offer(source)
        # A local user can already be choosing a destination when the sender
        # finishes its native file dialog. Verify the offer in the timeline.
        wait(lambda: "客服样本.bin\r\n512017 字节" in value(panel, 2311), "No Host file offer")
        user.SetForegroundWindow(panel)
        print("LOCAL_ACCEPT 请点选择保存位置", flush=True)
        chooser(session_pid, saved, True)
        wait(saved.exists, "Host failed to publish file")
        assert saved.read_bytes() == source.read_bytes()
        v.saved()
        print("PASS Viewer to Host SHA256",
              hashlib.sha256(saved.read_bytes()).hexdigest(),
              flush=True)
        source = root / '客户样本.bin'
        source.write_bytes(hashlib.shake_256(b'host fixture').digest(731033))
        saved = root / '客服收到.bin'
        user.SetForegroundWindow(panel)
        print("LOCAL_FILE 请在会话沟通点击发送文件", flush=True)
        chooser(session_pid, source, True)
        v.accept(saved)
        wait(saved.exists, "Viewer failed to publish file")
        assert saved.read_bytes() == source.read_bytes()
        wait(lambda: "对方已保存" in value(panel, 2311), "No Host file receipt")
        print("PASS Host to Viewer SHA256",
              hashlib.sha256(saved.read_bytes()).hexdigest(),
              flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=Path, required=True)
    parser.add_argument('--signaling', type=Path, required=True)
    checks = parser.add_mutually_exclusive_group()
    checks.add_argument('--files-only', action='store_true')
    checks.add_argument('--text-only', action='store_true')
    parser.add_argument('--address', default='127.0.0.1')
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--viewer', type=Path)
    group.add_argument('--linux')
    parser.add_argument('--linux-driver', help='Absolute WSL path of linux_conversation_peer.py')
    args = parser.parse_args()
    if args.linux and not args.linux_driver:
        parser.error("--linux needs --linux-driver")
    verify(args)
