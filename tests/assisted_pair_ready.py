"""Attended entry for one staged Windows pair. No unattended approval path."""
import argparse
from contextlib import contextmanager
import ctypes as c
from ctypes import wintypes as w
import json
import os
import re
from pathlib import Path
import struct
import sys
import time
from types import SimpleNamespace

from assisted import Refused, digest, require
from assisted_pair import Plan, ROLES, execute, reserve
from field_results import unique


def wait_for(path, guard):
    while not path.is_file():
        guard()
        time.sleep(.1)
    guard()


def check_receipt(path, plan, role, entry):
    raw = path.read_bytes()
    require(len(raw) <= 512 and not path.is_symlink() and
            json.loads(raw.decode("ascii"), object_pairs_hook=unique) == dict(
                batch=plan.data["batch"], plan=plan.sha256, role=role,
                entry=entry, prepared=list(ROLES), transfer="local-pipe"), "wrong-readiness")


class Attended:
    """Keep the original station, staging, ledger and report format intact."""
    def __init__(self, station, inbox, role, entry, ui):
        self.station = station
        self.settings = station.settings
        self.ledger = station.ledger
        self.inbox = inbox
        self.role = role
        self.entry = entry
        self.ui = ui
        self.confirmed = False
        self.transferred = False

    def check(self, target):
        require(not (self.inbox.parent / "cancel").exists(), "local-stop")
        self.station.check(target)

    def confirm(self, role, plan, guard):
        require(role == self.role and role in ROLES and not self.confirmed, "wrong-role")
        # A cancelled offer must never open a second prompt, even before binding.
        reserve(self.ledger, plan.data["batch"] + ".offered", consume=True)
        ready = self.inbox / "ready.json"
        wait_for(ready, guard)

        def validate():
            guard()
            plan.check_time()
            check_receipt(ready, plan, role, self.entry)
            require(digest(Path(__file__)) == self.entry, "entry-changed")
            require(not (self.inbox / "both-bound").exists(), "premature-release")

        validate()
        choice = self.ui.choose(role, plan, validate)
        validate()
        require(choice == role, "not-confirmed")
        self.plan_hash = plan.sha256
        self.confirmed = True

    def wait_peer(self, guard):
        require(self.confirmed, "not-confirmed")
        # The coordinator only publishes this after both original bound records.
        release = self.inbox / "both-bound"
        wait_for(release, guard)
        require(not release.is_symlink() and release.read_bytes() == self.plan_hash.encode("ascii"),
                "wrong-release")

    def read_code(self, guard):
        self.wait_peer(guard)
        require(self.role == "viewer", "wrong-role")
        return self.transfer(guard)

    def transfer(self, guard, code=None):
        require(self.confirmed and not self.transferred and
                (self.role == "host") == (code is not None), "wrong-transfer")
        self.transferred = True
        return transfer_once(self.inbox, self.role, self.plan_hash, guard, code)

    @contextmanager
    def launch(self, run, role, profile, guard):
        require(role == self.role, "wrong-role")
        self.wait_peer(guard)
        if role == "host":
            self.ui.present_card()
        with self.station.launch(run, role, profile, guard) as endpoint:
            yield HostTransfer(endpoint, self, guard) if role == "host" else endpoint
        require(self.transferred, "missing-transfer")


class HostTransfer:
    """Adapt the original endpoint without writing any digits to the terminal."""
    def __init__(self, endpoint, station, guard):
        self.endpoint = endpoint
        self.station = station
        self.guard = guard

    def __getattr__(self, name):
        return getattr(self.endpoint, name)

    def show_code(self, code):
        self.guard()
        self.station.ui.check_card()
        self.station.transfer(self.guard, code)

    def clear_code(self):
        self.guard()
        self.station.ui.check_card()


def transfer_once(inbox, role, plan_hash, guard, code=None):
    """The guest administrator publishes a random local pipe only after both bindings."""
    receipt = inbox / "pipe.txt"
    wait_for(receipt, guard)
    require(receipt.stat().st_size <= 128 and not receipt.is_symlink(), "pipe-receipt")
    side, plan, nonce = receipt.read_text("ascii").split("|")
    require(side == role and plan == plan_hash and re.fullmatch("[0-9a-f]{32}", nonce),
            "wrong-pipe")
    guard()
    with local_pipe(nonce, guard) as (read, write):
        require(read(1) == b"R", "pipe-not-ready")
        if role == "host":
            require(re.fullmatch("[0-9]{12}", code), "invalid-code")
            write(code.encode("ascii"))
            require(read(1) == b"A", "pipe-ack")
        else:
            code = read(12).decode("ascii")
            require(re.fullmatch("[0-9]{12}", code), "invalid-code")
        write(b"K")
        guard()
        return code if role == "viewer" else None


@contextmanager
def local_pipe(nonce, guard):
    from assisted_pair_win import bind, k, close

    connect = bind(k, "CreateFileW", w.HANDLE, w.LPCWSTR, w.DWORD, w.DWORD,
                   c.c_void_p, w.DWORD, w.DWORD, w.HANDLE)
    peek = bind(k, "PeekNamedPipe", w.BOOL, w.HANDLE, c.c_void_p, w.DWORD,
                c.c_void_p, c.POINTER(w.DWORD), c.c_void_p)
    read_file, write_file = (bind(k, f, w.BOOL, w.HANDLE, c.c_void_p, w.DWORD,
                                  c.POINTER(w.DWORD), c.c_void_p) for f in ("ReadFile", "WriteFile"))
    # OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION.
    pipe = connect(r"\\.\pipe\wrd-transfer-" + nonce, 0xc0000000, 0, None, 3, 0x110000, None)
    require(pipe and pipe != w.HANDLE(-1).value, "pipe-open")
    try:
        deadline = time.monotonic() + 12

        def read(count):
            size = w.DWORD()
            while True:
                guard()
                require(time.monotonic() < deadline and
                        peek(pipe, None, 0, None, c.byref(size), None), "pipe-stopped")
                if size.value >= count:
                    break
                time.sleep(.025)
            buf = c.create_string_buffer(count)
            require(read_file(pipe, buf, count, c.byref(size), None) and size.value == count,
                    "short-transfer")
            return buf.raw

        def write(data):
            guard()
            size = w.DWORD()
            require(write_file(pipe, data, len(data), c.byref(size), None)
                    and size.value == len(data), "short-transfer")

        yield read, write
    finally:
        close(pipe)


CANCEL = 2
BUTTON = {"host": 101, "viewer": 102}


def dialog_template(role, plan):
    """A small Win32 dialog with Cancel first in the tab order and as default."""
    def wide(s):
        return (s + "\0").encode("utf-16-le")

    name = role.title()
    data = plan.data
    text = (f"本机角色    {name}      {data[role]['ip']}\r\n"
            f"Host  {data['host']['ip']}    →    Viewer  {data['viewer']['ip']}\r\n"
            f"批次    {data['batch']}\r\n"
            f"截止    {data['end']}\r\n"
            f"清单 SHA-256\r\n{plan.sha256[:32]}\r\n{plan.sha256[32:]}\r\n\r\n"
            "仅一次直连。双方确认后自动传码并发起请求。\r\n"
            "Host 另行确认后可被远程控制，可随时停止共享。")
    # DS_CENTER | DS_SETFONT | DS_MODALFRAME | WS_CAPTION | WS_SYSMENU
    buf = bytearray(struct.pack("<IIHhhhhHH", 0x00c808c0, 0, 3, 0, 0, 290, 187, 0, 0))
    buf += wide("wRD · 159 · " + name) + struct.pack("<H", 9) + wide("Microsoft YaHei UI")

    def item(kind, key, style, x, y, width, height, label):
        buf.extend(bytes(-len(buf) % 4))
        buf.extend(struct.pack("<IIhhhhHHH", 0x50000000 | style, 0, x, y, width, height,
                               key, 0xffff, kind))
        buf.extend(wide(label) + b"\0\0")

    item(0x82, 100, 0, 12, 9, 266, 140, text)
    item(0x80, CANCEL, 0x10001, 12, 155, 86, 21, "取消")
    item(0x80, BUTTON[role], 0x10000, 109, 155, 169, 21, "仅本轮授权 " + name)
    return bytes(buf)


def choose(role, plan, guard):
    from assisted_pair_win import bind, k, u

    callback = c.WINFUNCTYPE(w.LPARAM, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
    create = bind(u, "CreateDialogIndirectParamW", w.HWND, w.HANDLE, c.c_void_p,
                  w.HWND, callback, w.LPARAM)
    show = bind(u, "ShowWindow", w.BOOL, w.HWND, c.c_int)
    destroy = bind(u, "DestroyWindow", w.BOOL, w.HWND)
    peek = bind(u, "PeekMessageW", w.BOOL, c.POINTER(w.MSG), w.HWND, w.UINT, w.UINT, w.UINT)
    dialog_message = bind(u, "IsDialogMessageW", w.BOOL, w.HWND, c.POINTER(w.MSG))
    dispatch = bind(u, "DispatchMessageW", w.LPARAM, c.POINTER(w.MSG))
    module = bind(k, "GetModuleHandleW", w.HANDLE, w.LPCWSTR)
    result = None

    @callback
    def handler(hwnd, message, key, source):
        nonlocal result
        if message == 0x110:  # WM_INITDIALOG
            return 1
        if message == 0x10:  # WM_CLOSE
            result = "cancel"
            return 1
        if message == 0x111:  # WM_COMMAND, only accept our role button's BN_CLICKED
            result = "cancel"
            if key == BUTTON[role] and source and source == u.GetDlgItem(hwnd, key):
                result = role
            return 1
        return 0

    guard()
    template = c.create_string_buffer(dialog_template(role, plan))
    window = create(module(None), template, None, handler, 0)
    require(window, "dialog-create")
    try:
        show(window, 5)
        msg = w.MSG()
        while result is None:
            guard()
            for _ in range(64):
                if result is not None or not peek(c.byref(msg), None, 0, 0, 1):
                    break
                require(msg.message != 0x12, "local-stop")
                if not dialog_message(window, c.byref(msg)):
                    u.TranslateMessage(c.byref(msg))
                    dispatch(c.byref(msg))
            if result is None:
                time.sleep(.05)
        guard()
        return result
    finally:
        require(destroy(window), "dialog-cleanup")


def process_image(pid):
    from assisted_pair_win import close, open_process
    from assisted_windows import identity

    handle = open_process(0x101000, False, pid)
    require(handle, "process-changed")
    try:
        return identity(SimpleNamespace(pid=pid, handle=handle))
    finally:
        close(handle)


class LocalUI:
    choose = staticmethod(choose)

    def __init__(self, role, server=None, card=None):
        if role == "host":
            require(server and 0 < server <= 0xffffffff, "missing-server")
            self.parent = process_image(os.getppid())
            self.server = process_image(server)
            runtime = Path(sys.executable)
            require(self.parent[2] == runtime and
                    self.server[2] == runtime.parent.parent / "server" / "wRDSignaling.exe",
                    "wrong-console-program")
            self.card = card
            self.check_card()

    def check_card(self):
        from assisted_pair_win import u
        from verify_support_windows import cls

        pid = w.DWORD()
        require(self.card and u.GetWindowThreadProcessId(self.card, c.byref(pid))
                and pid.value == self.parent[0] and cls(self.card).lower() == "static"
                and u.IsWindowVisible(self.card) and not u.IsIconic(self.card)
                and self.parent == process_image(os.getppid())
                and self.server == process_image(self.server[0]), "changed-test-card")

    def present_card(self):
        from assisted_pair_win import bind, u

        self.check_card()
        # Raise the pilot's own full-screen card without changing focus or any terminal.
        position = bind(u, "SetWindowPos", w.BOOL, w.HWND, w.HWND, c.c_int, c.c_int,
                        c.c_int, c.c_int, w.UINT)
        require(position(self.card, None, 0, 0, 0, 0, 0x13), "card-position")
        self.check_card()


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--authorize", required=True, choices=ROLES)
    parser.add_argument("--plan-sha256", required=True)
    parser.add_argument("--entry-sha256", required=True)
    parser.add_argument("--transfer", choices=("local-pipe",), required=True)
    parser.add_argument("--server-pid", type=int)
    parser.add_argument("--card", type=int)
    for key in ("plan", "client", "profile", "output"):
        parser.add_argument("--" + key, required=True, type=Path)
    args = parser.parse_args()
    require(sys.platform == "win32" and __debug__, "requires-windows")
    from assisted_pair_win import Station

    inbox = Path(__file__).resolve().parent / "inbox"
    require(args.plan == inbox / "plan.json" and args.profile == inbox / "signaling.conf"
            and digest(Path(__file__)) == args.entry_sha256, "wrong-entry")
    args.role, args.check = args.authorize, None
    plan = Plan.load(args.plan, args.plan_sha256)
    ui = LocalUI(args.role, args.server_pid, args.card)
    station = Attended(Station(), inbox, args.role, args.entry_sha256, ui)
    execute(plan, args, station)


if __name__ == "__main__":
    try:
        main()
    except (Exception, KeyboardInterrupt) as exc:
        reason = str(exc) if isinstance(exc, Refused) else type(exc).__name__
        print("Stopped: " + reason, file=sys.stderr)
        # Before staging there is no JSONL yet. Let the lab distinguish these
        # fixed failure categories without recording console contents.
        sys.exit({"wrong-console-program": 21, "changed-test-card": 22,
                  "process-changed": 23, "not-local-console": 24,
                  "desktop-changed": 25, "dialog-create": 26}.get(reason, 1))
