"""Exercise the production Windows support windows without sharing a desktop."""
import argparse
import ctypes as c
from ctypes import wintypes as w
import json
import struct
import zlib
from pathlib import Path
import subprocess
import time
import zipfile

from verify_apps import focused_control
from verify_product_version import product_version

u = c.windll.user32
callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
u.GetDlgItem.argtypes = [w.HWND, c.c_int]
u.GetDlgItem.restype = w.HWND
u.GetParent.argtypes = [w.HWND]
u.GetParent.restype = w.HWND
u.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
u.SendMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
u.SendMessageW.restype = w.LPARAM
u.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
u.GetWindowTextLengthW.argtypes = [w.HWND]
u.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
u.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, c.c_int]
u.IsWindowVisible.argtypes = [w.HWND]
u.RedrawWindow.argtypes = [w.HWND, c.c_void_p, w.HANDLE, w.UINT]
u.EnumWindows.argtypes = [callback, w.LPARAM]
u.EnumChildWindows.argtypes = [w.HWND, callback, w.LPARAM]


def text(hwnd):
    buf = c.create_unicode_buffer(u.SendMessageW(hwnd, 0xE, 0, 0) + 1)
    u.SendMessageW(hwnd, 0xD, len(buf), c.addressof(buf))
    return buf.value


def cls(hwnd):
    buf = c.create_unicode_buffer(256)
    u.GetClassNameW(hwnd, buf, len(buf))
    return buf.value


def windows(pid, kind):
    found = []

    @callback
    def visit(hwnd, unused):
        current = w.DWORD()
        u.GetWindowThreadProcessId(hwnd, c.byref(current))
        if current.value == pid and cls(hwnd) == kind and u.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    u.EnumWindows(visit, 0)
    return found


def wait(predicate, label):
    end = time.monotonic() + 25
    while time.monotonic() < end:
        value = predicate()
        if value:
            return value
        time.sleep(.05)
    raise RuntimeError(label)


def click(hwnd, control):
    child = u.GetDlgItem(hwnd, control)
    assert child
    u.PostMessageW(hwnd, 0x111, control, child)


def save(hwnd, pid, path, launcher):
    click(hwnd, 12)
    dialog = wait(lambda: next((h for h in windows(pid, "#32770") if h != launcher), None), "No save dialog")
    edits = []

    @callback
    def child(h, unused):
        if cls(h) == "Edit" and cls(u.GetParent(h)) == "ComboBox" and u.IsWindowVisible(h):
            edits.append(h)
        return True

    u.EnumChildWindows(dialog, child, 0)
    assert len(edits) == 1, edits
    value = c.create_unicode_buffer(str(path))
    u.SendMessageW(edits[0], 0xC, 0, c.addressof(value))
    u.PostMessageW(dialog, 0x111, 1, u.GetDlgItem(dialog, 1))
    wait(path.exists, "Archive was not saved")
    wait(lambda: "Saved" in text(u.GetDlgItem(hwnd, 22)) or "已保存" in text(u.GetDlgItem(hwnd, 22)), "Save did not complete")


def screenshot(hwnd, path, *, offscreen):
    """Capture either the visible DWM frame or a window-rendered client area."""
    g = c.windll.gdi32
    dwm = c.windll.dwmapi
    dwm.DwmGetWindowAttribute.argtypes = [w.HWND, w.DWORD, c.c_void_p, w.DWORD]
    u.SetWindowPos.argtypes = [w.HWND, w.HWND, c.c_int, c.c_int, c.c_int, c.c_int, w.UINT]
    u.GetWindowLongW.argtypes = [w.HWND, c.c_int]
    u.GetClientRect.argtypes = [w.HWND, c.POINTER(w.RECT)]
    u.PrintWindow.argtypes = [w.HWND, w.HDC, w.UINT]
    u.SetThreadDpiAwarenessContext.argtypes = [c.c_void_p]
    u.SetThreadDpiAwarenessContext.restype = c.c_void_p
    u.GetDC.argtypes = [w.HWND]; u.GetDC.restype = w.HDC
    u.ReleaseDC.argtypes = [w.HWND, w.HDC]
    g.CreateCompatibleDC.argtypes = [w.HDC]; g.CreateCompatibleDC.restype = w.HDC
    g.CreateDIBSection.argtypes = [w.HDC, c.c_void_p, w.UINT, c.POINTER(c.c_void_p), w.HANDLE, w.DWORD]
    g.CreateDIBSection.restype = w.HBITMAP
    g.SelectObject.argtypes = [w.HDC, w.HANDLE]; g.SelectObject.restype = w.HANDLE
    g.DeleteObject.argtypes = [w.HANDLE]; g.DeleteDC.argtypes = [w.HDC]
    g.BitBlt.argtypes = [w.HDC, c.c_int, c.c_int, c.c_int, c.c_int, w.HDC, c.c_int, c.c_int, w.DWORD]
    previous_dpi = u.SetThreadDpiAwarenessContext(c.c_void_p(-4))
    restore_z_order = False
    dc = memory = bitmap = old = None
    try:
        rect = w.RECT()
        if offscreen:
            # Exclude DWM-only decorations and never read the desktop DC.
            assert u.GetClientRect(hwnd, c.byref(rect))
        else:
            was_topmost = bool(u.GetWindowLongW(hwnd, -20) & 0x00000008)
            assert u.SetWindowPos(hwnd, w.HWND(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010)
            restore_z_order = not was_topmost
            time.sleep(.12)
            assert dwm.DwmFlush() == 0
            assert dwm.DwmGetWindowAttribute(hwnd, 9, c.byref(rect), c.sizeof(rect)) == 0
            dc = u.GetDC(None)
            assert dc
        width, height = rect.right - rect.left, rect.bottom - rect.top
        assert width > 0 and height > 0
        header = c.create_string_buffer(struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, width*height*4, 0, 0, 0, 0))
        memory = g.CreateCompatibleDC(dc)
        assert memory
        pixels = c.c_void_p()
        bitmap = g.CreateDIBSection(memory, header, 0, c.byref(pixels), None, 0)
        assert bitmap and pixels.value
        old = g.SelectObject(memory, bitmap)
        assert old
        settings = offscreen and path.name.startswith("settings-")
        if offscreen:
            # PrintWindow can return a partial last child even after GdiFlush.
            # Compare fresh DIBs on these static pages, then require the actual
            # controls and text. A stable blank or a changing page still fails.
            previous = None
            for attempt in range(5):
                c.memset(pixels, 0, width * height * 4)
                # RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW
                assert u.RedrawWindow(hwnd, None, None, 0x0001 | 0x0004 | 0x0080 | 0x0100)
                flags = 0x1 if settings else 0x1 | 0x2
                assert u.PrintWindow(hwnd, memory, flags), f"PrintWindow failed for {path.name}"
                assert g.GdiFlush()
                bgra = c.string_at(pixels, width * height * 4)
                if not settings or bgra == previous:
                    break
                if attempt:
                    print(f"{path.name} changed on capture {attempt + 1}", flush=True)
                previous = bgra
                time.sleep(.04)
            else:
                raise AssertionError(f"No stable PrintWindow image for {path.name}")
        else:
            assert g.BitBlt(memory, 0, 0, width, height, dc, rect.left, rect.top, 0x00CC0020 | 0x40000000)
            assert g.GdiFlush()
            bgra = c.string_at(pixels, width * height * 4)
        rgb = bytearray(width*height*3)
        rgb[0::3], rgb[1::3], rgb[2::3] = bgra[2::4], bgra[1::4], bgra[0::4]
        if offscreen and rgb.count(rgb[:3]) == width * height:
            raise AssertionError(f"Blank PrintWindow image for {path.name}")
        if settings:
            # Require contrasting foreground and background in each region.
            # Stay inside the Save button to check its white text separately.
            def has_ink(left, top, right, bottom):
                red = bytearray()
                for y in range(top * height // 500, bottom * height // 500):
                    start = (y * width + left * width // 712) * 3
                    end = (y * width + right * width // 712) * 3
                    red.extend(rgb[start:end:3])
                return min(red) < 218 and max(red) > 240
            for row in range(4):
                y = 132 + row * 74
                assert has_ink(178, y + 5, 470, y + 55), (path.name, row, "title")
                assert has_ink(505, y + 8, 690, y + 60), (path.name, row, "value")
            assert has_ink(539, 452, 604, 484), (path.name, "cancel")
            assert has_ink(626, 456, 685, 479), (path.name, "save")
        raw = b"".join(b"\0" + rgb[y*width*3:(y+1)*width*3] for y in range(height))
        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind+data))
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width,height,8,2,0,0,0)) + chunk(b"IDAT",zlib.compress(raw)) + chunk(b"IEND", b""))
    finally:
        if old: g.SelectObject(memory, old)
        if bitmap: g.DeleteObject(bitmap)
        if memory: g.DeleteDC(memory)
        if dc: u.ReleaseDC(None, dc)
        if restore_z_order:
            u.SetWindowPos(hwnd, w.HWND(-2), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010)
        if previous_dpi: u.SetThreadDpiAwarenessContext(previous_dpi)


def check_settings_keys(settings):
    # Post to a control in the tested dialog only. The real launcher loop
    # must route keys to its modeless settings window, including Escape.
    def key(control, vk):
        # Switching pages destroys and recreates the fields with the same IDs.
        def focused():
            current = u.GetDlgItem(settings, control)
            return current if current and focused_control(settings) == current else None

        hwnd = wait(focused, f"Missing focus on settings control {control}")
        assert u.PostMessageW(hwnd, 0x100, vk, 1)  # WM_KEYDOWN
        assert u.PostMessageW(hwnd, 0x101, vk, 0xC0000001)  # WM_KEYUP

    key(3010, 0x27)  # Right to Video
    wait(lambda: u.SendMessageW(u.GetDlgItem(settings, 3011), 0xF0, 0, 0) == 1,
         "Right did not select Video")
    key(3011, 0x25)  # Left to General
    wait(lambda: u.SendMessageW(u.GetDlgItem(settings, 3010), 0xF0, 0, 0) == 1,
         "Left did not select General")
    key(3010, 9)  # Tab through editable fields
    key(3050, 9)
    key(3051, 0x1B)  # Escape


def run(binary, out, *, offscreen=False):
    if not __debug__:
        raise RuntimeError("Test assertions must be enabled")
    method = "PrintWindow" if offscreen else "BitBlt"
    out = out / f"{binary.stem}-{method}-{time.time_ns()}"
    out.mkdir(parents=True)
    print("Capture method:", method, flush=True)

    def capture(hwnd, name):
        screenshot(hwnd, out / name, offscreen=offscreen)
        print("Screenshot:", out / name, flush=True)

    # A local closed port prevents this UI-only test from opening a public room.
    proc = subprocess.Popen([str(binary), "--signaling-server=127.0.0.1:9"])
    try:
        launcher = wait(lambda: next(iter(windows(proc.pid, "#32770")), None), "No launcher")
        def open_settings():
            u.PostMessageW(launcher, 0x111, 806, 0)
            dialog = wait(lambda: next((h for h in windows(proc.pid, "#32770")
                                       if h != launcher and u.GetDlgItem(h, 3010)), None),
                          "No settings")
            assert text(dialog) in ("Settings", "设置")
            return dialog

        settings = open_settings()
        check_settings_keys(settings)
        wait(lambda: settings not in windows(proc.pid, "#32770"), "Escape did not close Settings")
        assert launcher in windows(proc.pid, "#32770")
        settings = open_settings()
        for index, controls in enumerate([
                ("ComboBox", "ComboBox", "ComboBox", "Button"),
                ("ComboBox", "ComboBox", "Button", "ComboBox"),
                ("ComboBox", "Button", "Static", "Static"),
                ("Static",) * 4]):
            u.SendMessageW(u.GetDlgItem(settings, 3010 + index), 0xF5, 0, 0)  # BM_CLICK
            wait(lambda: u.SendMessageW(u.GetDlgItem(settings, 3010 + index), 0xF0, 0, 0) == 1,
                 "Page is not selected")
            for n, expected in enumerate(controls):
                assert cls(u.GetDlgItem(settings, 3050 + n)) == expected
                assert text(u.GetDlgItem(settings, 3060 + n))
            assert text(u.GetDlgItem(settings, 3101))
            assert text(u.GetDlgItem(settings, 3102))
            assert not u.GetDlgItem(settings, 3050 + len(controls))
            time.sleep(.25)  # Wait for native button selection animations before capture.
            capture(settings, f"settings-{index}.png")
        click(settings, 2)
        wait(lambda: settings not in windows(proc.pid, "#32770"), "Settings did not close")
        u.PostMessageW(launcher, 0x111, 804, 0)  # About
        about = wait(lambda: next(iter(windows(proc.pid, "wRD.Support")), None), "No About")
        version = "v" + product_version()
        wait(lambda: text(u.GetDlgItem(about, 10)).startswith(version + " ("),
             "About does not show the expected product version and Chromium baseline")
        assert cls(u.GetDlgItem(about, 10)) == "Static"
        assert "Windows" in text(u.GetDlgItem(about, 26))
        assert "BSD-3-Clause" in text(u.GetDlgItem(about, 28))
        capture(about, "about.png")
        click(about, 14)
        licenses = wait(lambda: next((h for h in windows(proc.pid, "wRD.Support") if u.GetDlgItem(h, 17)), None), "No licenses")
        assert cls(u.GetDlgItem(licenses, 17)) == "Button"
        for index in range(3):
            previous = text(u.GetDlgItem(licenses, 10))
            click(licenses, [17, 30, 31][index])
            if index:
                wait(lambda: text(u.GetDlgItem(licenses, 10)) != previous, "Notice selection did not update")
            assert len(text(u.GetDlgItem(licenses, 10))) > 1000
        click(licenses, 17)
        wait(lambda: "BSD 3-Clause" in text(u.GetDlgItem(licenses, 34)), "No license heading")
        term = c.create_unicode_buffer("Redistribution")
        u.SendMessageW(u.GetDlgItem(licenses, 18), 0xC, 0, c.addressof(term))
        click(licenses, 19)
        wait(lambda: "selected" in text(u.GetDlgItem(licenses, 22)) or "已定位" in text(u.GetDlgItem(licenses, 22)), "Search failed")
        capture(licenses, "licenses.png")
        archive = out / (binary.stem + "-licenses.zip")
        save(licenses, proc.pid, archive, launcher)
        with zipfile.ZipFile(archive) as package:
            assert set(package.namelist()) == {"LICENSE", "THIRD_PARTY_NOTICES.txt", "RUST_LIBRARY_NOTICES.html"}
            assert b"wingerZYM" in package.read("LICENSE")
            assert b"Chromium" in package.read("THIRD_PARTY_NOTICES.txt")
        u.PostMessageW(launcher, 0x111, 801, 0)  # Diagnostics
        diag = wait(lambda: next((h for h in windows(proc.pid, "wRD.Support") if u.GetDlgItem(h, 20)), None), "No diagnostics")
        assert not u.IsWindowVisible(u.GetDlgItem(diag, 10))
        capture(diag, "diagnostics.png")
        click(diag, 32)
        wait(lambda: u.IsWindowVisible(u.GetDlgItem(diag, 10)), "Preview did not expand")
        preview = wait(lambda: text(u.GetDlgItem(diag, 10)), "No preview")
        capture(diag, "diagnostics-expanded.png")
        archive = out / (binary.stem + "-diagnostics.zip")
        save(diag, proc.pid, archive, launcher)
        with zipfile.ZipFile(archive) as package:
            for name in package.namelist():
                assert name in {"manifest.json", "system.json", "session.json", "events.jsonl", "video_samples.jsonl", "performance.jsonl"}
                body = package.read(name).decode()
                assert body in preview.replace("\r\n", "\n")
            assert json.loads(package.read("manifest.json"))["contains_raw_logs"] is False
        u.PostMessageW(launcher, 0x111, 800, 0)
        wait(lambda: len(windows(proc.pid, "wRD.Support")) == 4, "No connection information")
        connection = next(h for h in windows(proc.pid,"wRD.Support") if u.GetDlgItem(h,100))
        assert not u.IsWindowVisible(u.GetDlgItem(connection,10))
        capture(connection, "connection.png")
        click(connection,32)
        wait(lambda: u.IsWindowVisible(u.GetDlgItem(connection,10)), "Connection details did not expand")
        capture(connection, "connection-expanded.png")
        click(connection,32)
        wait(lambda: not u.IsWindowVisible(u.GetDlgItem(connection,10)), "Connection details did not collapse")
        # Leave all support windows open: closing the launcher must drain their
        # message loops and any export workers instead of leaking the process.
        u.PostMessageW(launcher, 0x10, 0, 0)
        assert proc.wait(timeout=30) == 0
        print("PASS", binary.name, "About, offline licenses, ZIP preview and shutdown", flush=True)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--offscreen", action="store_true",
                        help="Use PrintWindow for the client area on an isolated desktop")
    args = parser.parse_args()
    run(args.bin.resolve(strict=True), args.out.resolve(), offscreen=args.offscreen)
