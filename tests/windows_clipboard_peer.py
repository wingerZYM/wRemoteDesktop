"""Run a Windows Host and native multiline edit control on the interactive station."""
from contextlib import ExitStack, contextmanager
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import uuid

from verify_apps import user, wait
from verify_conversation import line_reader, stop
from verify_host_disconnect import consent_window
from verify_text_clipboard import WindowsEdit


@contextmanager
def private_viewer_station():
    """Give the Viewer and its test editor a separate Win32 clipboard."""
    handle = wintypes.HANDLE
    for name, result, args in [
        ("CreateWindowStationW", handle, [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, handle]),
        ("CreateDesktopW", handle, [wintypes.LPCWSTR, handle, handle, wintypes.DWORD, wintypes.DWORD, handle]),
        ("GetProcessWindowStation", handle, []), ("GetThreadDesktop", handle, [wintypes.DWORD]),
        ("SetProcessWindowStation", wintypes.BOOL, [handle]), ("SetThreadDesktop", wintypes.BOOL, [handle]),
        ("CloseWindowStation", wintypes.BOOL, [handle]), ("CloseDesktop", wintypes.BOOL, [handle]),
    ]:
        fn = getattr(user, name)
        fn.argtypes, fn.restype = args, result

    def checked(result):
        if not result:
            raise ctypes.WinError(ctypes.get_last_error())
        return result

    old_station = checked(user.GetProcessWindowStation())
    old_desktop = checked(user.GetThreadDesktop(ctypes.windll.kernel32.GetCurrentThreadId()))
    with ExitStack() as stack:
        # Windows provides a separate noninteractive station for this logon.
        # The sharing dialog stays on WinSta0.
        class SecurityAttributes(ctypes.Structure):
            _fields_ = [("size", wintypes.DWORD), ("descriptor", handle), ("inherit", wintypes.BOOL)]
        descriptor = handle()
        convert = ctypes.WinDLL("advapi32", use_last_error=True).ConvertStringSecurityDescriptorToSecurityDescriptorW
        convert.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, ctypes.POINTER(handle), handle]
        checked(convert("D:P(A;;GA;;;OW)(A;;GA;;;SY)", 1, ctypes.byref(descriptor), None))
        free = ctypes.windll.kernel32.LocalFree
        free.argtypes = [handle]
        stack.callback(free, descriptor)
        sa = SecurityAttributes(ctypes.sizeof(SecurityAttributes), descriptor, False)
        station = checked(user.CreateWindowStationW(None, 0, 0x02000000, ctypes.byref(sa)))
        stack.callback(user.CloseWindowStation, station)

        def name(obj):
            buffer = ctypes.create_unicode_buffer(256)
            size = wintypes.DWORD()
            checked(user.GetUserObjectInformationW(handle(obj), 2, buffer, ctypes.sizeof(buffer), ctypes.byref(size)))
            return buffer.value
        assert name(old_station) != name(station) and name(station).lower() != "winsta0"
        checked(user.SetProcessWindowStation(station))
        try:
            desktop_name = "wRD-" + uuid.uuid4().hex
            desktop = checked(user.CreateDesktopW(desktop_name, None, None, 0, 0xf01ff, ctypes.byref(sa)))
            stack.callback(user.CloseDesktop, desktop)
            checked(user.SetThreadDesktop(desktop))
            yield name(station) + "\\" + desktop_name
        finally:
            checked(user.SetProcessWindowStation(old_station))
            checked(user.SetThreadDesktop(old_desktop))



def run_on_desktop(desktop, argv):
    """Launch with STARTUPINFO.lpDesktop, which subprocess does not expose."""
    import msvcrt

    class StartupInfo(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("reserved", wintypes.LPWSTR),
                    ("desktop", wintypes.LPWSTR), ("title", wintypes.LPWSTR),
                    ("geometry", wintypes.DWORD * 7), ("flags", wintypes.DWORD),
                    ("show", wintypes.WORD), ("reserved_size", wintypes.WORD),
                    ("reserved2", wintypes.LPVOID), ("input", wintypes.HANDLE),
                    ("output", wintypes.HANDLE), ("error", wintypes.HANDLE)]

    class ProcessInfo(ctypes.Structure):
        _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE),
                    ("pid", wintypes.DWORD), ("tid", wintypes.DWORD)]

    si = StartupInfo()
    si.cb, si.desktop, si.flags = ctypes.sizeof(si), desktop, 0x100
    si.input, si.output, si.error = (msvcrt.get_osfhandle(stream.fileno())
                                    for stream in (sys.stdin, sys.stdout, sys.stderr))
    for handle in (si.input, si.output, si.error):
        os.set_handle_inheritable(handle, True)
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    create = kernel.CreateProcessW
    create.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.LPVOID, wintypes.LPVOID,
                       wintypes.BOOL, wintypes.DWORD, wintypes.LPVOID, wintypes.LPCWSTR,
                       ctypes.POINTER(StartupInfo), ctypes.POINTER(ProcessInfo)]
    pi = ProcessInfo()
    line = ctypes.create_unicode_buffer(subprocess.list2cmdline(argv))
    if not create(argv[0], line, None, None, True, 0, None, None, ctypes.byref(si), ctypes.byref(pi)):
        raise ctypes.WinError(ctypes.get_last_error())
    kernel.CloseHandle(wintypes.HANDLE(pi.thread))
    process = wintypes.HANDLE(pi.process)
    try:
        kernel.WaitForSingleObject(process, wintypes.DWORD(0xffffffff))
        code = wintypes.DWORD()
        if not kernel.GetExitCodeProcess(process, ctypes.byref(code)):
            raise ctypes.WinError(ctypes.get_last_error())
        return code.value
    finally:
        kernel.CloseHandle(process)



def main():
    host = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory() as temp, ExitStack() as stack:
        profile = Path(temp) / "signaling.conf"
        profile.write_text(input().strip() + "\n", encoding="ascii")
        app = subprocess.Popen([host, "--role=host", "--desktop-session", f"--signaling-config={profile}"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        stack.callback(stop, app)
        lines = line_reader(app)
        print("CODE", lines("READY ").split()[1], flush=True)
        wait(lambda: consent_window(app.pid), "No visible Windows Host sharing prompt", 35)
        print("PROMPT native Windows Host dialog visible", flush=True)
        assert input().strip() == "clipboard"
        edit = WindowsEdit()
        stack.callback(user.DestroyWindow, edit.hwnd)
        print("EDITOR_READY", flush=True)
        for line in sys.stdin:
            cmd = json.loads(line)
            if cmd["op"] == "copy":
                edit.copy(cmd["text"])
                print("COPIED", flush=True)
            elif cmd["op"] in ("paste", "digest"):
                digest = hashlib.sha256(edit.paste().encode()).hexdigest()
                print(cmd["op"].upper(), digest, flush=True)
            elif cmd["op"] == "disconnect":
                stop(app)
                print("HOST_STOPPED", flush=True)
            elif cmd["op"] == "done":
                break
            else:
                raise ValueError(cmd["op"])
        stop(app)
        assert app.returncode == 0
        print("IDLE Windows session exited", flush=True)


if __name__ == "__main__":
    if sys.argv[1] == "--desktop":
        sys.exit(run_on_desktop(sys.argv[2], sys.argv[3:]))
    main()
