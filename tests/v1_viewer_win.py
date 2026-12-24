"""V1 Windows probe. Run beside the verified client on the test host.

The controller sends a private invitation, clock requests and stop over stdin.
Only the foreground Viewer's synthetic marker is read. No screen images or
invitations are written to disk.
"""
import argparse
import ctypes as C
from ctypes import wintypes as W
import json
from pathlib import Path
import struct
import subprocess
import sys
import threading
import time


def decode(top, bottom):
    """Check the two inverse rows, sync nibble and XOR before returning an ID."""
    if len(top) != 24 or len(bottom) != 24:
        return None
    bits = 0
    for a, b in zip(top, bottom):
        if abs(a - b) < 90:
            return None
        bits = bits * 2 + int(a > b)
    n = (bits >> 4) & 65535
    parity = (n ^ (n >> 4) ^ (n >> 8) ^ (n >> 12)) & 15
    if bits >> 20 == 10 and n and bits & 15 == parity:
        return n
    return None


def now():
    return time.perf_counter_ns() // 1000


def emit(*args):
    with output:
        print(json.dumps(args), flush=True)


def bind():
    u = C.WinDLL("user32")
    g = C.WinDLL("gdi32")
    u.SetProcessDpiAwarenessContext(C.c_void_p(-4))
    hwnd = W.HWND
    number = C.c_int
    for func, ret, *args in [
        (u.GetForegroundWindow, hwnd),
        (
            u.SendMessageTimeoutW,
            W.LPARAM,
            hwnd,
            W.UINT,
            W.WPARAM,
            W.LPARAM,
            W.UINT,
            W.UINT,
            C.POINTER(C.c_size_t),
        ),
        (u.GetWindowThreadProcessId, W.DWORD, hwnd, C.POINTER(W.DWORD)),
        (u.GetClassNameW, number, hwnd, W.LPWSTR, number),
        (u.IsWindowVisible, W.BOOL, hwnd),
        (u.GetWindowRect, W.BOOL, hwnd, C.POINTER(W.RECT)),
        (u.GetClientRect, W.BOOL, hwnd, C.POINTER(W.RECT)),
        (u.ClientToScreen, W.BOOL, hwnd, C.POINTER(W.POINT)),
        (u.SetForegroundWindow, W.BOOL, hwnd),
        (u.ShowWindow, W.BOOL, hwnd, number),
        (u.SetWindowPos, W.BOOL, hwnd, hwnd, number, number, number, number, W.UINT),
        (u.WindowFromPoint, hwnd, W.POINT),
        (u.GetDC, W.HDC, hwnd),
        (u.ReleaseDC, number, hwnd, W.HDC),
        (g.CreateCompatibleDC, W.HDC, W.HDC),
        (g.CreateCompatibleBitmap, W.HBITMAP, W.HDC, number, number),
        (g.SelectObject, W.HANDLE, W.HDC, W.HANDLE),
        (g.DeleteObject, W.BOOL, W.HANDLE),
        (g.DeleteDC, W.BOOL, W.HDC),
        (g.GetDIBits, number, W.HDC, W.HBITMAP, W.UINT, W.UINT, C.c_void_p, C.c_void_p, W.UINT),
        (g.BitBlt, W.BOOL, W.HDC, number, number, number, number, W.HDC, number, number, W.DWORD),
    ]:
        func.restype = ret
        func.argtypes = args
    return u, g


class MonitorInfo(C.Structure):
    _fields_ = [("size", W.DWORD), ("display", W.RECT), ("work", W.RECT), ("flags", W.DWORD)]


def monitors():
    """Mirror ViewerWindow::AvailableVideoArea before making any connection."""
    shcore = C.WinDLL("shcore")
    dpi = shcore.GetDpiForMonitor
    dpi.argtypes = [W.HANDLE, C.c_int, C.POINTER(W.UINT), C.POINTER(W.UINT)]
    dpi.restype = C.c_long
    u.AdjustWindowRectExForDpi.argtypes = [C.POINTER(W.RECT), W.DWORD, W.BOOL, W.DWORD, W.UINT]
    u.GetMonitorInfoW.argtypes = [W.HANDLE, C.POINTER(MonitorInfo)]
    result = []

    @C.WINFUNCTYPE(W.BOOL, W.HANDLE, W.HDC, C.POINTER(W.RECT), W.LPARAM)
    def measure(monitor, dc, rect, data):
        info = MonitorInfo()
        info.size = C.sizeof(info)
        x, y, chrome = W.UINT(), W.UINT(), W.RECT()
        if (
            not u.GetMonitorInfoW(monitor, C.byref(info))
            or dpi(monitor, 0, C.byref(x), C.byref(y))
            or not u.AdjustWindowRectExForDpi(C.byref(chrome), 0x00CF0000, True, 0, x.value)
        ):
            return False
        work = info.work
        result.append(
            dict(
                left=work.left,
                top=work.top,
                dpi=x.value,
                primary=bool(info.flags & 1),
                width=work.right - work.left - chrome.right + chrome.left,
                height=work.bottom - work.top - chrome.bottom + chrome.top,
            )
        )
        return True

    if not u.EnumDisplayMonitors(None, None, measure, 0) or not result:
        raise OSError("cannot determine Viewer work area")
    return result


def fits(monitor, w, h, left=None, top=None):
    x, y = monitor["left"], monitor["top"]
    if left is None:
        left = x
    if top is None:
        top = y
    return (
        x <= left
        and left + w <= x + monitor["width"]
        and y <= top
        and top + h <= y + monitor["height"]
    )


def owned(h, pid):
    owner = W.DWORD()
    name = C.create_unicode_buffer(128)
    u.GetWindowThreadProcessId(h, C.byref(owner))
    return (
        owner.value == pid
        and u.IsWindowVisible(h)
        and u.GetClassNameW(h, name, 128)
        and name.value == "ChromiumRemoteDesktopViewer"
    )


def size(h):
    rect = W.RECT()
    u.GetClientRect(h, C.byref(rect))
    return rect.right, rect.bottom


def caption_points(box, client_top):
    # Scan the actual non-client area. Window borders, caption and menu
    # heights vary with per-monitor DPI. Stop before the first client row.
    left, top, right, _ = box
    step = max(1, (client_top - top) // 24)
    for x in ((left + right) // 2, left + (right - left) // 3):
        for y in range(top + step, client_top, step):
            yield x, y


def caption_hit(h, pt):
    hit = C.c_size_t()
    coords = (pt.x & 65535) | ((pt.y & 65535) << 16)
    return (
        u.WindowFromPoint(pt) == h
        and u.SendMessageTimeoutW(h, 0x84, 0, coords, 2, 250, C.byref(hit))
        and hit.value == 2  # WM_NCHITTEST returned HTCAPTION.
    )


def focus_title(h, pid):
    # Never click inside a session, a dialog or an unrelated window.
    r, origin = W.RECT(), W.POINT()
    if not owned(h, pid) or not u.GetWindowRect(h, C.byref(r)) or not u.ClientToScreen(
        h, C.byref(origin)
    ):
        return
    points = caption_points((r.left, r.top, r.right, r.bottom), origin.y)
    pt = next((W.POINT(x, y) for x, y in points if caption_hit(h, W.POINT(x, y))), None)
    if pt is None:
        emit("no-caption", origin.y - r.top)
        return
    old = W.POINT()
    if not u.GetCursorPos(C.byref(old)) or not u.SetCursorPos(pt.x, pt.y):
        return
    try:
        current = W.POINT()
        if (
            owned(h, pid)
            and u.GetCursorPos(C.byref(current))
            and (current.x, current.y) == (pt.x, pt.y)
            and caption_hit(h, pt)
        ):
            emit("caption", pt.y - r.top, origin.y - r.top)
            u.mouse_event(2, 0, 0, 0, 0)
            u.mouse_event(4, 0, 0, 0, 0)
            time.sleep(0.25)
    finally:
        current = W.POINT()
        if u.GetCursorPos(C.byref(current)) and (current.x, current.y) == (pt.x, pt.y):
            u.SetCursorPos(old.x, old.y)


def locate(pid):
    windows = []

    @C.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def check(h, _):
        if owned(h, pid):
            windows.append(h)
        return True

    u.EnumWindows(check, 0)
    if len(windows) != 1:
        return None
    h = windows[0]
    u.ShowWindow(h, 9)
    for _ in range(3):
        r = W.RECT()
        u.GetWindowRect(h, C.byref(r))
        w, t = size(h)
        if not owned(h, pid):
            return None
        u.SetWindowPos(
            h,
            -1,
            args.left,
            args.top,
            width + r.right - r.left - w,
            height + r.bottom - r.top - t,
            0x40,
        )
        u.SetForegroundWindow(h)
        time.sleep(0.16)
        if size(h) == (width, height) and u.GetForegroundWindow() == h:
            break
    if args.focus_title and u.GetForegroundWindow() != h:
        focus_title(h, pid)
    return h


def visible(h, pid):
    if not owned(h, pid) or u.GetForegroundWindow() != h or size(h) != (width, height):
        return False
    for x in (1, width // 2, width - 2):
        for y in (1, height // 2, height - 2):
            p = W.POINT(x, y)
            if not u.ClientToScreen(h, C.byref(p)) or u.WindowFromPoint(p) != h:
                return False
    return True


def sample(h):
    # Two rows of 24 centres, scaled from the 3840 x 2160 source card.
    stride = width // 32
    w, t = stride * 24, height // 10
    src = u.GetDC(h)
    dc = g.CreateCompatibleDC(src)
    bm = g.CreateCompatibleBitmap(src, w, t)
    try:
        old = g.SelectObject(dc, bm)
        start = now()
        ok = g.BitBlt(dc, 0, 0, w, t, src, width // 8, (height - t) // 2, 0x00CC0020)
        stamp = (start + now()) // 2
        g.SelectObject(dc, old)
        data = bytearray(w * t * 4)
        info = struct.pack("<IiiHHIIiiII", 40, w, -t, 1, 32, 0, 0, 0, 0, 0, 0)
        if (
            not ok
            or g.GetDIBits(dc, bm, 0, t, (C.c_char * len(data)).from_buffer(data), info, 0) != t
        ):
            return stamp, None
        return stamp, decode(
            *[
                [data[4 * (y * w + x) + 1] for x in range(stride // 2, w, stride)]
                for y in (t // 2 - height // 24, t // 2 + height // 24)
            ]
        )
    finally:
        g.DeleteObject(bm)
        g.DeleteDC(dc)
        u.ReleaseDC(h, src)


def reader(app, first):
    for line in app.stdout:
        stamp = now()
        msg = line.decode(errors="replace").strip()
        if msg.startswith(
            (
                "FIRST_FRAME",
                "ICE_SELECTED ",
                "CONNECTED",
                "DISCONNECTED",
                "DIAG ",
                "VIDEO_",
                "ERROR",
                "REJECTED",
            )
        ):
            emit("event", stamp, msg)
        if msg.startswith("FIRST_FRAME"):
            first.set()


def control():
    for line in sys.stdin:
        stamp = now()
        if line.strip() == "clock":
            emit("clock", stamp, now())
        elif line.startswith("RDI1|") and not invitation:
            invitation.append(line.strip())
        else:
            break
    stop.set()


def main():
    threading.Thread(target=control, daemon=True).start()
    emit("ready")
    until = now() + 360_000_000
    while not invitation:
        if stop.wait(0.02) or now() > until:
            return
    if stop.is_set():
        return
    first = threading.Event()
    exe = Path(__file__).resolve().with_name("wRemoteDesktop.exe")
    app = subprocess.Popen(
        [exe, "--desktop-session", "--role=viewer"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
    )
    try:
        app.stdin.write((invitation[0] + "\n").encode("ascii"))
        app.stdin.flush()
        threading.Thread(target=reader, args=(app, first), daemon=True).start()
        h = None
        while app.poll() is None and now() < until and not stop.is_set():
            if not h:
                if first.wait(0.03):
                    h = locate(app.pid)
                    if not h:
                        time.sleep(0.03)
                        continue
                    emit("window", *size(h), u.GetForegroundWindow() == h)
                    due = now()
                else:
                    continue
            if stop.wait(max(0, (due - now() - 1500) / 1e6)):
                break
            while now() < due:
                pass
            if not visible(h, app.pid):
                emit("lost-foreground", now())
                break
            stamp, frame = sample(h)
            if u.GetForegroundWindow() != h:
                emit("lost-foreground", stamp)
                break
            emit("tick", stamp, frame)
            due += 50_000
    finally:
        app.stdin.close()
        try:
            app.wait(6)
        except subprocess.TimeoutExpired:
            app.terminate()
            app.wait(4)
        emit("exit", app.returncode)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--left", type=int)
    parser.add_argument("--top", type=int)
    parser.add_argument("--check-display", action="store_true", help="read only, no connection")
    parser.add_argument("--focus-title", action="store_true")
    parser.add_argument(
        "--marker-check", action="store_true", help="1600x900 tool check only, never a V1 sample"
    )
    args = parser.parse_args()
    width, height = (1600, 900) if args.marker_check else (3840, 2160)
    u, g = bind()
    output = threading.Lock()
    displays = monitors()
    if args.check_display:
        emit("displays", displays)
        sys.exit(0 if any(fits(m, 3840, 2160) for m in displays) else 2)
    if args.left is None or args.top is None:
        parser.error("choose the Viewer window's --left and --top from --check-display")
    if not any(fits(m, width, height, args.left, args.top) for m in displays):
        parser.error("selected work area cannot fit the Viewer client and window chrome")
    stop = threading.Event()
    invitation = []
    timer = C.WinDLL("winmm")
    kernel = C.WinDLL("kernel32")
    timer.timeBeginPeriod(1)
    kernel.SetThreadExecutionState(0x80000003)
    try:
        main()
    finally:
        kernel.SetThreadExecutionState(0x80000000)
        timer.timeEndPeriod(1)
