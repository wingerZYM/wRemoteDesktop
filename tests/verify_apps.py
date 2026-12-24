"""Windows GUI smoke test. Real clicks on the native consent dialog are left to the host user."""
import argparse
import ctypes
from ctypes import wintypes as win
from pathlib import Path
import re
import subprocess
import time
from tempfile import TemporaryDirectory

from signaling_fixture import windows_client, broker, make_full_invitation, post
from verify_product_version import product_version

user = ctypes.WinDLL("user32", use_last_error=True)
callback = ctypes.WINFUNCTYPE(win.BOOL, win.HWND, win.LPARAM)
user.EnumWindows.argtypes = [callback, win.LPARAM]
user.GetDlgItem.argtypes = [win.HWND, ctypes.c_int]
user.GetDlgItem.restype = win.HWND
user.GetWindowThreadProcessId.argtypes = [win.HWND, ctypes.POINTER(win.DWORD)]
user.GetWindowTextW.argtypes = [win.HWND, win.LPWSTR, ctypes.c_int]
user.SendMessageW.argtypes = [win.HWND, win.UINT, win.WPARAM, win.LPARAM]
user.PostMessageW.argtypes = [win.HWND, win.UINT, win.WPARAM, win.LPARAM]
user.IsWindowEnabled.argtypes = [win.HWND]
user.IsWindowVisible.argtypes = [win.HWND]
user.ClientToScreen.argtypes = [win.HWND, ctypes.POINTER(win.POINT)]
user.GetWindowRect.argtypes = [win.HWND, ctypes.POINTER(win.RECT)]

SRC_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BIN = SRC_ROOT / "out" / "remote_desktop"

def wait(read, message, seconds=45):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        value = read()
        if value:
            return value
        time.sleep(0.1)
    raise RuntimeError(message)

def focused_control(dialog):
    class GuiThreadInfo(ctypes.Structure):
        _fields_ = [("size", win.DWORD), ("flags", win.DWORD),
                    ("active", win.HWND), ("focus", win.HWND), ("capture", win.HWND),
                    ("menu", win.HWND), ("move", win.HWND), ("caret", win.HWND),
                    ("caret_rect", win.RECT)]

    info = GuiThreadInfo()
    info.size = ctypes.sizeof(info)
    thread = user.GetWindowThreadProcessId(dialog, None)
    user.GetGUIThreadInfo.argtypes = [win.DWORD, ctypes.POINTER(GuiThreadInfo)]
    return info.focus if user.GetGUIThreadInfo(thread, ctypes.byref(info)) else None


def window(process):
    result = []
    @callback
    def visit(hwnd, unused):
        pid = win.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == process.pid and user.GetDlgItem(hwnd, 2101):
            result.append(hwnd)
        return True
    user.EnumWindows(visit, 0)
    if process.poll() is not None:
        raise RuntimeError("GUI closed before inspection")
    return result[0] if result else None

def read_text(edit):
    buffer = ctypes.create_unicode_buffer(1024)
    user.SendMessageW(edit, 0x000D, len(buffer), ctypes.addressof(buffer))
    return buffer.value

def value(hwnd, control):
    return read_text(user.GetDlgItem(hwnd, control))

def paste_text(edit, text):
    buffer = ctypes.create_unicode_buffer(text)
    # A multiline Win32 edit raises EN_CHANGE on paste/EM_REPLACESEL.
    user.SendMessageW(edit, 0x00B1, 0, -1)
    user.SendMessageW(edit, 0x00C2, 1, ctypes.addressof(buffer))

def enter(hwnd, text):
    paste_text(user.GetDlgItem(hwnd, 2101), text)

def click_button(button):
    wait(lambda: user.IsWindowEnabled(button), "button unavailable")
    user.PostMessageW(button, 0x00F5, 0, 0)

def click(hwnd, control):
    click_button(user.GetDlgItem(hwnd, control))

def awaiting_host_consent(status):
    return status in ("收到协助请求，等待本机确认。", "控制人已请求连接，请在本机确认共享。",
                      "Request received. Allow sharing on this computer.",
                      "Connection requested. Allow sharing on this computer.")


def support_code(hwnd):
    text = value(hwnd, 2101)
    if re.fullmatch(r"[0-9]{4}( [0-9]{4}){2}", text):
        text = text.replace(" ", "")
    return text if len(text) == 12 and text.isascii() and text.isdigit() else None


def child_pids(parent_pid, executable):
    class ProcessEntry(ctypes.Structure):
        _fields_ = [("dwSize", win.DWORD), ("cntUsage", win.DWORD), ("pid", win.DWORD),
                    ("heap", ctypes.c_size_t), ("module", win.DWORD), ("threads", win.DWORD),
                    ("parent", win.DWORD), ("priority", win.LONG), ("flags", win.DWORD),
                    ("exe", win.WCHAR * 260)]
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateToolhelp32Snapshot.restype = win.HANDLE
    kernel.Process32FirstW.argtypes = kernel.Process32NextW.argtypes = [win.HANDLE, ctypes.POINTER(ProcessEntry)]
    kernel.CloseHandle.argtypes = [win.HANDLE]
    snapshot = kernel.CreateToolhelp32Snapshot(2, 0)
    if snapshot == ctypes.c_void_p(-1).value:
        raise ctypes.WinError()
    children = set()
    item = ProcessEntry()
    item.dwSize = ctypes.sizeof(item)
    try:
        found = kernel.Process32FirstW(snapshot, ctypes.byref(item))
        while found:
            if item.parent == parent_pid and item.exe.lower() == executable.lower():
                children.add(item.pid)
            found = kernel.Process32NextW(snapshot, ctypes.byref(item))
    finally:
        kernel.CloseHandle(snapshot)
    return children


def video_window(parent_pid, executable="wRemoteDesktop.exe"):
    children = child_pids(parent_pid, executable) or child_pids(parent_pid, "wRDViewer.exe")
    windows = []
    @callback
    def visit(hwnd, unused):
        pid = win.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value in children:
            name = ctypes.create_unicode_buffer(80)
            user.GetClassNameW.argtypes = [win.HWND, win.LPWSTR, ctypes.c_int]
            user.GetClassNameW(hwnd, name, len(name))
            if name.value == "ChromiumRemoteDesktopViewer":
                windows.append(hwnd)
        return True
    user.EnumWindows(visit, 0)
    return windows[0] if len(windows) == 1 else None


class ClickTarget:
    """Only the Viewer window receives synthetic input. The Host must click this checkbox over WebRTC."""
    def __init__(self):
        user.CreateWindowExW.argtypes = [win.DWORD, win.LPCWSTR, win.LPCWSTR, win.DWORD,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, win.HWND, win.HMENU, win.HINSTANCE, win.LPVOID]
        user.CreateWindowExW.restype = win.HWND
        user.WindowFromPoint.argtypes = [win.POINT]
        user.WindowFromPoint.restype = win.HWND
        user.GetClientRect.argtypes = [win.HWND, ctypes.POINTER(win.RECT)]
        user.DestroyWindow.argtypes = [win.HWND]
        self.width, self.height = user.GetSystemMetrics(0), user.GetSystemMetrics(1)
        self.x, self.y = self.width - 115, 110
        self.hwnd = user.CreateWindowExW(8, "BUTTON", "Remote click test", 0x90000003,
            self.x-70, self.y-16, 140, 32, None, None, None, None)
        if not self.hwnd:
            raise ctypes.WinError()

    def pump(self):
        msg = win.MSG()
        while user.PeekMessageW(ctypes.byref(msg), None, 0, 0, 1):
            user.TranslateMessage(ctypes.byref(msg))
            user.DispatchMessageW(ctypes.byref(msg))
        return user.SendMessageW(self.hwnd, 0x00F0, 0, 0) == 1

    def click_through_viewer(self, viewer):
        self.pump()
        if user.WindowFromPoint(win.POINT(self.x, self.y)) != self.hwnd:
            raise RuntimeError("Test target is obscured; input skipped")
        rect = win.RECT()
        user.GetClientRect(viewer, ctypes.byref(rect))
        scale = min(1, rect.right / self.width, rect.bottom / self.height)
        x = int((rect.right - self.width * scale) / 2 + self.x * scale)
        y = int((rect.bottom - self.height * scale) / 2 + self.y * scale)
        for msg, flags in ((0x0200, 0), (0x0201, 1), (0x0202, 0)):
            user.PostMessageW(viewer, msg, flags, (y << 16) | x)

    def close(self):
        user.DestroyWindow(self.hwnd)


def check_admin_button(host, viewer):
    # Both clients inherit the test process's token. Never activate the UAC button here.
    button = user.GetDlgItem(host, 2106)
    assert button and not user.GetDlgItem(viewer, 2106), "Host-only administrator button missing or misplaced"
    elevated = bool(ctypes.windll.shell32.IsUserAnAdmin())
    assert bool(user.IsWindowEnabled(button)) == (not elevated)
    labels = ("完全控制已授权", "Full control granted") if elevated else ("授权完全控制", "Grant full control")
    assert read_text(button).removesuffix("…") in labels


def verify(bin_dir, profile, share, full_invitation=False, startup_only=False):
    apps = []
    target = None
    try:
        for role in ("host", "viewer"):
            apps.append(subprocess.Popen([windows_client(bin_dir, role), "--role=" + role, f"--signaling-config={profile}"]))
        host, viewer = [wait(lambda p=p: window(p), "window missing") for p in apps]
        version = product_version()
        host_title = read_text(host)
        title_pattern = rf"远程桌面 · 被控端 v{re.escape(version)} \([1-9][0-9]*\)"
        if (bin_dir / "wRemoteDesktop.exe").is_file():
            assert host_title in ("wRemoteDesktop · 获取协助", "wRemoteDesktop · Get help")
            assert read_text(viewer) == "wRemoteDesktop"
        else:
            assert re.fullmatch(title_pattern, host_title), host_title
            assert read_text(viewer) == host_title.replace("被控端", "控制端")
        first = wait(lambda: support_code(host), "Host did not display a code")
        if user.GetDlgItem(host, 2114):
            # The settings control belongs in the draggable header above the
            # code. A second system menu row would change the design again.
            user.GetMenu.argtypes = [win.HWND]
            assert not user.GetMenu(host)
            assert value(host, 2114) in ("菜单", "Menu", "设置", "Settings")
            rect = win.RECT()
            assert user.GetWindowRect(user.GetDlgItem(host, 2114), ctypes.byref(rect))
            point = win.POINT(0, (rect.top + rect.bottom) // 2)
            origin = win.POINT()
            assert user.ClientToScreen(host, ctypes.byref(origin))
            point.x = origin.x + 80
            hit = user.SendMessageW(host, 0x0084, 0, ((point.y & 0xffff) << 16) | (point.x & 0xffff))
            assert hit == 2, "Host header is not draggable"
        options = user.GetDlgItem(host, 2112)
        if options:
            assert not user.IsWindowVisible(user.GetDlgItem(host, 2106))
            click(host, 2112)
            wait(lambda: user.IsWindowVisible(user.GetDlgItem(host, 2106)), "Options did not expand")
        check_admin_button(host, viewer)
        click(host, 2104)
        code = wait(lambda: s if (s := support_code(host)) and s != first else None, "Code did not rotate")
        assert post(profile, "/assist/claim", first)[0] == 404
        if startup_only:
            print("PASS Host administrator button, Viewer controls, code registration and rotation", flush=True)
            return
        enter(viewer, make_full_invitation(profile, code) if full_invitation else code)
        click(viewer, 2102)
        wait(lambda: awaiting_host_consent(value(host, 2105)), "Host did not request local consent")
        check_admin_button(host, viewer)
        video = wait(lambda: video_window(apps[1].pid), "Viewer video window missing")
        target = ClickTarget()
        target.click_through_viewer(video)
        until = time.monotonic() + 1
        while time.monotonic() < until:
            assert not target.pump() and "已显示远程桌面" not in value(viewer, 2105)
            time.sleep(.02)
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS before consent: remote click had no effect, no frame, replay refused", flush=True)
        if share:
            print("AWAITING SHARE: please click Share on the Windows Host now", flush=True)
            status = wait(lambda: s if "已显示远程桌面" in (s := value(viewer, 2105)) else None,
                          "No decoded frame after consent", 75)
            time.sleep(.5)
            target.click_through_viewer(video)
            wait(target.pump, "The Host checkbox did not receive the Viewer click", 10)
            print("PASS after consent:", status, "and real remote mouse click", flush=True)
        user.PostMessageW(host, 0x0010, 0, 0)
        apps[0].wait(timeout=16)
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS old code rejected after Host exit; independent service still responding", flush=True)
    finally:
        if target:
            target.close()
        for p in reversed(apps):
            if p.poll() is not None:
                continue
            hwnd = window(p)
            if hwnd:
                user.PostMessageW(hwnd, 0x0010, 0, 0)
            try:
                p.wait(timeout=12)
            except subprocess.TimeoutExpired:
                p.terminate()
                p.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=DEFAULT_BIN)
    parser.add_argument("--config", type=Path, help="Use an existing signaling server profile")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check-invitations", action="store_true",
                      help="Check support code and full invitation with a local test broker")
    mode.add_argument("--wait-for-share", action="store_true")
    mode.add_argument("--startup-only", action="store_true", help="Check role windows and rotate a code without requesting sharing or elevation")
    args = parser.parse_args()
    if args.check_invitations and args.config:
        parser.error("--check-invitations requires the local test broker")
    user.SetProcessDPIAware()
    if args.config:
        verify(args.bin.resolve(), args.config.resolve(strict=True), args.wait_for_share,
               startup_only=args.startup_only)
    else:
        with TemporaryDirectory() as tmp, broker(args.bin.resolve(), Path(tmp)) as profile:
            if args.check_invitations:
                for full in (False, True):
                    verify(args.bin.resolve(), profile, share=False, full_invitation=full)
            else:
                verify(args.bin.resolve(), profile, args.wait_for_share, startup_only=args.startup_only)
