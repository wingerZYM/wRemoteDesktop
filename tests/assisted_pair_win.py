"""Console-only Windows adapter for the fixed assisted pair exercise."""
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import hashlib
from ipaddress import IPv4Address
import msvcrt
import os
from pathlib import Path
import sys
import time
from types import SimpleNamespace

from assisted import Refused, require
from assisted_windows import (UI, bind, close, desktop_name, foreground, k, thread_desktop,
                              u, windows)
from signaling_fixture import post


shell = c.WinDLL("shell32")
advapi = c.WinDLL("advapi32")
iphlp = c.WinDLL("iphlpapi")
active_session = bind(k, "WTSGetActiveConsoleSessionId", w.DWORD)
process_session = bind(k, "ProcessIdToSessionId", w.BOOL, w.DWORD, c.POINTER(w.DWORD))
open_process = bind(k, "OpenProcess", w.HANDLE, w.DWORD, w.BOOL, w.DWORD)
open_token = bind(advapi, "OpenProcessToken", w.BOOL, w.HANDLE, w.DWORD, c.POINTER(w.HANDLE))
token_info = bind(advapi, "GetTokenInformation", w.BOOL, w.HANDLE, c.c_int, c.c_void_p,
                  w.DWORD, c.POINTER(w.DWORD))
sid_size = bind(advapi, "GetLengthSid", w.DWORD, c.c_void_p)
get_addresses = bind(iphlp, "GetIpAddrTable", w.DWORD, c.c_void_p, c.POINTER(w.DWORD), w.BOOL)
get_routes = bind(iphlp, "GetIpForwardTable", w.DWORD, c.c_void_p, c.POINTER(w.DWORD), w.BOOL)
u.IsIconic.argtypes = [w.HWND]


def local_identity():
    name, length = c.create_unicode_buffer(256), w.DWORD(256)
    require(k.GetComputerNameW(name, c.byref(length)), "computer-name")
    token = w.HANDLE()
    require(open_token(w.HANDLE(-1), 8, c.byref(token)), "token")
    try:
        user = c.create_string_buffer(1024)
        require(token_info(token, 1, user, len(user), c.byref(length)), "token-user")
        sid = c.c_void_p.from_buffer(user)
        raw = c.string_at(sid, sid_size(sid))
        return hashlib.sha256(name.value.upper().encode() + b"\0" + raw).hexdigest()
    finally:
        close(token)


def ipv4_table(function, columns):
    # MIB_IPADDRROW and MIB_IPFORWARDROW are DWORD-aligned. The final
    # two USHORTs of MIB_IPADDRROW occupy one DWORD.
    size = w.DWORD()
    require(function(None, c.byref(size), False) == 122 and 4 <= size.value <= 1048576,
            "network-unavailable")
    table = (w.DWORD * ((size.value + 3) // 4))()
    require(function(table, c.byref(size), False) == 0 and 1 + table[0] * columns <= len(table),
            "network-changed")
    for index in range(table[0]):
        offset = 1 + index * columns
        yield table[offset:offset + columns]


def check_network(expected):
    addresses = []
    for addr, _, mask, *_ in ipv4_table(get_addresses, 6):
        ip = IPv4Address(addr.to_bytes(4, "little"))
        if not ip.is_loopback:
            addresses.append((str(ip), mask))
    require(addresses == [(expected, 0x00ffffff)]
            and not any(row[1] == 0 for row in ipv4_table(get_routes, 14)), "unexpected-network")


def read_local(guard, length, *, secret=False):
    result = ""
    while True:
        guard()
        if not msvcrt.kbhit():
            time.sleep(.1)
            continue
        ch = msvcrt.getwch()
        if ch in ("\r", "\n"):
            print(flush=True)
            return result
        if ch in ("\x03", "\x1b"):
            raise Refused("local-stop")
        if ch == "\b" and result:
            result = result[:-1]
            print("\b \b", end="", flush=True)
        elif ch.isascii() and ch.isalnum() and len(result) < length:
            result += ch
            print("*" if secret else ch, end="", flush=True)
        else:
            raise Refused("unexpected-input")


class Station:
    def __init__(self):
        # Use the same Windows known folder as prefs::Directory(), never
        # environment variables supplied by the launcher.
        folder = c.create_unicode_buffer(260)
        require(shell.SHGetFolderPathW(None, 0x001c, None, 0, folder) == 0 and folder.value,
                "local-app-data")
        root = Path(folder.value)
        self.settings = root / "wRD" / "settings.json"
        self.ledger = root / "wRD-Assisted-Used"
        self.desk = thread_desktop(k.GetCurrentThreadId())

    def identity(self):
        return local_identity()

    def check(self, target):
        session = w.DWORD()
        require(sys.stdin.isatty() and sys.stdout.isatty() and not shell.IsUserAnAdmin()
                and process_session(os.getpid(), c.byref(session))
                and 0 < session.value == active_session() < 0xffffffff
                and not u.GetSystemMetrics(0x1000), "not-local-console")
        require(thread_desktop(k.GetCurrentThreadId()) == self.desk
                and desktop_name(self.desk).lower() == foreground().lower() == "default",
                "desktop-changed")
        require(self.identity() == target["identity"], "wrong-station")
        require("WRD_HOST_GRANT_FILE" not in os.environ
                and not os.path.lexists(Path.home() / ".wrd-host-grant"), "existing-host-grant")
        check_network(target["ip"])

    def confirm(self, role, plan, guard):
        print(f"Batch {plan.data['batch']}    {plan.data['host']['ip']} -> {plan.data['viewer']['ip']}")
        print(f"Plan SHA-256 {plan.sha256}\nEnds {plan.data['end']}. One direct connection.")
        print("Host sharing requires local approval and permits remote control. "
              "Use the Host stop bar, Esc during input, Ctrl+C or the stop file to abort.")
        print(f"Type {role.upper()} and Enter to authorize this role: ", end="", flush=True)
        require(read_local(guard, len(role)) == role.upper(), "not-confirmed")

    def read_code(self, guard):
        print("Enter the 12 digits shown by the Host and press Enter: ", end="", flush=True)
        return read_local(guard, 12, secret=True)

    @contextmanager
    def launch(self, run, role, profile, guard):
        from assisted_pair import child_session

        with child_session(run, role, profile, guard) as child:
            # Keep the process handle open throughout UI observation. PID reuse
            # cannot transfer this handle to another process.
            handle = open_process(0x101000, False, child.process.pid)
            require(handle, "process-changed")
            endpoint = None
            try:
                require(child.process.poll() is None, "process-changed")
                proc = SimpleNamespace(handle=handle, pid=child.process.pid)
                ui = UI(run, ("Default", guard, self.desk), proc)
                endpoint = Endpoint(child, ui, profile)
                yield endpoint
            finally:
                close(handle)
                if endpoint:
                    endpoint.clear_code()


class Endpoint:
    def __init__(self, child, ui, profile):
        self.ui = ui
        self.profile = profile
        self.poll = child.poll
        self.connect = child.connect
        self.render = child.render
        self.shown = False
        self.indicator = None
        self.canvas = None

    def show_code(self, code):
        self.ui.check()
        self.shown = True
        # Write only to the local console. Never put it in a command or log.
        for ch in "Host code  " + code:
            msvcrt.putwch(ch)

    def clear_code(self):
        if self.shown:
            for ch in "\r" + " " * 24 + "\r":
                msvcrt.putwch(ch)
            self.shown = False

    def dialog(self, titles):
        self.ui.check()
        found = [hwnd for hwnd in windows(self.ui.proc.pid, "#32770")
                 if self.ui.read(hwnd) in titles]
        require(len(found) <= 1, "ambiguous-window")
        return found[0] if found else None

    def prompt(self):
        # Only observe the native request. There is no approve action.
        return self.dialog(("远程协助 · 共享请求", "Remote Assistance · Sharing request"))

    def bar(self):
        dialog = self.dialog(("远程协助 · 正在共享", "Remote Assistance · Sharing"))
        if not dialog:
            return False
        stop = u.GetDlgItem(dialog, 1001)
        require(not u.IsIconic(dialog) and u.GetDlgItem(dialog, 2150) and stop
                and self.ui.read(stop) in ("停止共享", "Stop sharing"), "wrong-stop-control")
        require(self.indicator in (None, (dialog, stop)), "changed-stop-control")
        self.indicator = (dialog, stop)
        return True

    def stop_sharing(self):
        require(self.bar(), "lost-stop-control")
        self.ui.command(self.indicator[0], 1001)

    def visible(self):
        self.ui.check()
        found = windows(self.ui.proc.pid, "ChromiumRemoteDesktopViewer")
        require(len(found) <= 1, "ambiguous-viewer")
        if not found or u.IsIconic(found[0]):
            return False
        self.ui.check(found[0])
        require(self.canvas in (None, found[0]), "changed-viewer")
        self.canvas = found[0]
        return True

    def code_invalid(self, code):
        return post(self.profile, "/assist/claim", code)[0] == 404
