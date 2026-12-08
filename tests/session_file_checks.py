"""Verify the two customer-only controls and transfers on a live Windows Host."""
import ctypes
from ctypes import wintypes as win
import hashlib
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from verify_apps import callback, user, value, wait


def class_name(hwnd):
    name = ctypes.create_unicode_buffer(100)
    user.GetClassNameW(hwnd, name, len(name))
    return name.value


def owned_window(title, session_pid, window_class="wRDFileUpload", visible=True):
    windows = []
    @callback
    def visit(hwnd, unused):
        pid = win.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == session_pid and (not visible or user.IsWindowVisible(hwnd)) and class_name(hwnd) == window_class:
            name = ctypes.create_unicode_buffer(100)
            user.GetWindowTextW(hwnd, name, len(name))
            if name.value == title:
                windows.append(hwnd)
        return True
    user.EnumWindows(visit, 0)
    return windows


def fill_picker(owner, path):
    # Fill only the filename edit of the picker owned by the transfer dialog.
    # Leave the actual Open/Save action to the person at the Host.
    user.GetWindow.argtypes = [win.HWND, win.UINT]
    user.GetWindow.restype = win.HWND
    dialog = wait(lambda: owned_picker(owner), "Customer did not open the Windows picker", 240)[0]
    set_picker_path(dialog, path)
    print("LOCAL_PICKER", path, flush=True)


def filename_control(dialog):
    known, candidates = [], []
    user.GetParent.argtypes = [win.HWND]
    user.GetParent.restype = win.HWND
    user.GetDlgCtrlID.argtypes = [win.HWND]
    @callback
    def child(control, unused):
        if class_name(control) == "Edit" and user.IsWindowVisible(control):
            parent = user.GetParent(control)
            if class_name(parent) == "ComboBox":
                candidates.append(control)
                if user.GetDlgCtrlID(parent) == 1148:
                    known.append(control)
        return True
    user.EnumChildWindows(dialog, child, 0)
    edits = known or candidates
    return edits[0] if len(edits) == 1 else None



def set_picker_path(dialog, path):
    edit = wait(lambda: filename_control(dialog), "No unique filename control", 20)
    filename = ctypes.create_unicode_buffer(str(path))
    user.SendMessageW(edit, 0x000C, 0, ctypes.addressof(filename))


def host_session_pid(hwnd):
    host_pid = win.DWORD()
    user.GetWindowThreadProcessId(hwnd, ctypes.byref(host_pid))
    query = f"""(Get-CimInstance Win32_Process -Filter "ParentProcessId={host_pid.value} AND Name='wRDHost.exe'").ProcessId"""
    return int(subprocess.check_output(["powershell", "-NoProfile", "-Command", query],
                                              creationflags=subprocess.CREATE_NO_WINDOW))


def verify_files(hwnd, action, check_local_restart, host_send_only):
    session_pid = host_session_pid(hwnd)
    user.GetWindowRect.argtypes = [win.HWND, ctypes.POINTER(win.RECT)]
    user.GetClassNameW.argtypes = [win.HWND, win.LPWSTR, ctypes.c_int]
    user.SetWindowPos.argtypes = [win.HWND, win.HWND, ctypes.c_int, ctypes.c_int,
                                  ctypes.c_int, ctypes.c_int, win.UINT]
    user.EnumChildWindows.argtypes = [win.HWND, callback, win.LPARAM]
    user.IsWindowVisible.argtypes = [win.HWND]
    user.WindowFromPoint.argtypes = [win.POINT]
    user.WindowFromPoint.restype = win.HWND
    # Put just this test's Host in the primary monitor for targeted Viewer input.
    user.SetWindowPos(hwnd, -1, 32, 32, 0, 0, 0x0001 | 0x0040)
    modern = value(hwnd, 2108).startswith("会话沟通")
    denial = "打开沟通面板需要在本机操作。" if modern else "发送文件需要在本机操作。"
    try:
        for control, message in [(2108, denial),
                                 (2106, "授权完全控制需要在本机操作。")]:
            button = user.GetDlgItem(hwnd, control)
            wait(lambda: user.IsWindowEnabled(button), "Host control unavailable")
            rect = win.RECT()
            if not user.GetWindowRect(button, ctypes.byref(rect)):
                raise RuntimeError("Missing Host control")
            x, y = (rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2
            if user.WindowFromPoint(win.POINT(x, y)) != button:
                raise RuntimeError("Host control obscured")
            action("click", point=[x / (user.GetSystemMetrics(0) - 1), y / (user.GetSystemMetrics(1) - 1)])
            wait(lambda: value(hwnd, 2105) == message, "Remote mouse was not explicitly rejected", 5)
            # Clear only the test status so a stale denial cannot satisfy the key assertion.
            for key in ("space", "Return"):
                blank = ctypes.create_unicode_buffer("")
                user.SendMessageW(user.GetDlgItem(hwnd, 2105), 0x000C, 0, ctypes.addressof(blank))
                action(key)
                wait(lambda: value(hwnd, 2105) == message, f"Remote {key} was not explicitly rejected", 5)
            print("PASS REMOTE_MOUSE_SPACE_ENTER_BLOCKED", control, flush=True)
    finally:
        user.SetWindowPos(hwnd, -2, 0, 0, 0, 0, 0x0001 | 0x0002)

    if modern:
        print("LOCAL_CHAT click 会话沟通 on the Host", flush=True)
        wait(lambda: owned_window("会话沟通", session_pid, "wRDConversation"),
             "Customer did not open the conversation", 240)

    with TemporaryDirectory(prefix="wrd-host-files-") as temp:
        source = Path(temp) / "from-windows.bin"
        destination = Path(temp) / "saved-on-windows.bin"
        source.write_bytes(hashlib.shake_256(b"Windows fixture").digest(731033))
        if not host_send_only:
            action("offer", timeout=35)
            if destination.exists():
                raise RuntimeError("Windows wrote the destination before approval")
            if modern:
                panel = owned_window("会话沟通", session_pid, "wRDConversation")[0]
                wait(lambda: user.IsWindowVisible(user.GetDlgItem(user.GetDlgItem(panel, 2311), 2314)), "No Windows offer")
                print("LOCAL_RECEIVE click 选择保存位置…; wait for filename; confirm Save", flush=True)
            else:
                print("LOCAL_RECEIVE choose Save location; wait for filename; then confirm Save", flush=True)
            receive = wait(lambda: owned_window("wRD · 接收文件", session_pid, visible=not modern),
                           "No receiver dialog", 240)[0]
            fill_picker(receive, destination)
            wait(destination.exists, "Windows did not publish the received file", 240)
            expected = hashlib.shake_256(b"Linux fixture").digest(512017)
            if hashlib.sha256(destination.read_bytes()).digest() != hashlib.sha256(expected).digest():
                raise RuntimeError("Windows received different file contents")
            print("PASS LINUX_TO_WINDOWS 512017 SHA256", hashlib.sha256(expected).hexdigest(), flush=True)
        wait(lambda: user.IsWindowEnabled(user.GetDlgItem(hwnd, 2108)), "Host did not finish receiving")
        print("LOCAL_SEND click 发送文件…; wait for filename; then confirm Open", flush=True)
        send = wait(lambda: owned_window("wRD · 发送文件", session_pid, visible=not modern), "No customer-initiated transfer", 240)[0]
        fill_picker(send, source)
        # The offer metadata is sent only after the customer confirms the source.
        wait(lambda: not owned_picker(send), "Local Open was not confirmed", 240)
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        action("accept", name=source.name, size=source.stat().st_size, sha256=digest, timeout=45)
        print("PASS WINDOWS_TO_LINUX", source.stat().st_size, "SHA256", digest, flush=True)
    if check_local_restart:
        print("LOCAL_RESTART click Restart as administrator and choose No in UAC", flush=True)
        wait(lambda: "未切换到管理员模式" in value(hwnd, 2107), "No canceled local UAC request", 240)
        print("PASS LOCAL_RESTART_UAC_CANCELED", flush=True)


def owned_picker(owner):
    result = []
    @callback
    def visit(hwnd, unused):
        if user.GetWindow(hwnd, 4) == owner and class_name(hwnd) == "#32770" and user.IsWindowVisible(hwnd):
            result.append(hwnd)
        return True
    user.EnumWindows(visit, 0)
    return result
