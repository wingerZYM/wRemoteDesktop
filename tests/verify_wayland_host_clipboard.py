"""Windows Viewer and native Host clipboard acceptance. Replaces both clipboards."""
import argparse
from contextlib import ExitStack
import ctypes
from ctypes import wintypes
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from signaling_fixture import broker, post
from verify_apps import user, wait
from verify_conversation import line_reader, own, stop
from verify_text_clipboard import WindowsEdit


class ViewerEvents:
    def __init__(self, viewer):
        self.clipboard = []
        self.lock = threading.Lock()
        self.frame = threading.Event()
        self.frame_size = None

        def read():
            for raw in viewer.stdout:
                line = raw.decode("utf8").strip()
                if line.startswith("FIRST_FRAME "):
                    self.frame_size = line
                    self.frame.set()
                elif line.startswith("CLIPBOARD_"):
                    with self.lock:
                        self.clipboard.append(line)
                    print(line, flush=True)
            self.frame.set()

        threading.Thread(target=read, daemon=True).start()

    def snapshot(self):
        with self.lock:
            return list(self.clipboard)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--signaling-bin", type=Path, required=True)
    parser.add_argument("--address", required=True)
    parser.add_argument("--backend", choices=["wayland", "x11", "windows"], default="wayland")
    parser.add_argument("peer", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if not args.peer:
        parser.error("specify a clipboard peer command on a dedicated Host desktop")

    def send(app, line):
        app.stdin.write((line + "\n").encode("utf8"))
        app.stdin.flush()

    with ExitStack() as stack:
        temp = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        profile = stack.enter_context(broker(args.signaling_bin, temp, options=(
            "--listen-address=" + args.address, "--advertise-host=" + args.address)))

        def launch(argv):
            app = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            stack.callback(stop, app)
            return app

        peer = launch(args.peer)
        viewer_prefix = []
        if args.backend == "windows":
            from windows_clipboard_peer import private_viewer_station
            desktop = stack.enter_context(private_viewer_station())
            viewer_prefix = [sys.executable, "-Bu", Path(__file__).with_name("windows_clipboard_peer.py"),
                             "--desktop", desktop]
        edit = WindowsEdit()
        stack.callback(user.DestroyWindow, edit.hwnd)
        sentinel = "Windows 连接前的验收文本"
        edit.copy(sentinel)
        expect = line_reader(peer)
        send(peer, profile.read_text().strip())
        code = expect("CODE ").split()[1]
        viewer = launch([*viewer_prefix, args.viewer, "--role=viewer", "--desktop-session", "--clipboard-diagnostics",
                         "--signaling-config=" + str(profile)])
        events = ViewerEvents(viewer)
        send(viewer, code)
        print(expect("PROMPT "), flush=True)
        assert events.frame.wait(115) and events.frame_size, "No first frame after local approval"
        print(events.frame_size, flush=True)
        send(peer, "clipboard")
        expect("EDITOR_READY")
        if args.backend != "windows":
            video = wait(lambda: own(viewer.pid, "ChromiumRemoteDesktopViewer"), "Viewer window missing")
        if args.backend == "wayland":
            # Establish a real Wayland input serial in the fullscreen editor before
            # it takes ownership of CLIPBOARD.
            rect = wintypes.RECT()
            assert user.GetClientRect(video, ctypes.byref(rect))
            center = rect.right // 2 | (rect.bottom // 2 << 16)
            for msg, flags in ((0x0200, 0), (0x0201, 1), (0x0202, 0)):
                user.SendMessageW(video, msg, flags, center)
                time.sleep(.08)
            expect("EDITOR_CLICK", 10)
        # Clipboard activity while the operator handles the picker precedes the
        # controlled copy/paste cases. Snapshot separately for each case.

        def command(op, **kwargs):
            send(peer, json.dumps(dict(op=op, **kwargs)))

        def host_digest():
            command("digest")
            return expect("DIGEST ", 5).split()[1]

        expected_events = events.snapshot()

        def check(sender, text, label):
            before = len(expected_events)
            digest = hashlib.sha256(text.encode()).hexdigest()
            if sender == "Viewer":
                edit.copy(text)
                direction = "SENT"
            else:
                command("copy", text=text)
                expect("COPIED")
                direction = "RECEIVED"
            expected_events.append(f"CLIPBOARD_{direction} {len(text.encode())}")
            wait(lambda: len(events.snapshot()) > before, "Missing " + direction, 10)
            if sender == "Viewer":
                def host_matches():
                    command("paste")
                    return expect("PASTE ", 5) == "PASTE " + digest
                wait(host_matches, "Wrong Host paste", 10)
            else:
                wait(lambda: edit.paste() == text, "Wrong Windows paste", 10)
            sequence = user.GetClipboardSequenceNumber()
            time.sleep(1.2)
            assert sequence == user.GetClipboardSequenceNumber(), "Unexpected clipboard rewrite"
            assert events.snapshot() == expected_events, f"Unexpected clipboard traffic {events.snapshot()}"
            print(f"PASS {label} {sender} bytes={len(text.encode())} SHA256={digest} events=1 echo=0",
                  flush=True)

        one = "Windows 复制给被控端 🪟\n第二行\n\n最后一行。\n"
        two = "Host 复制给控制端 🐧\n换行后含有中文和 emoji 🙂\n"
        check("Viewer", one, "multiline")
        check("Host", two, "multiline")
        check("Host", one, "host-recopies-A-after-B")
        assert edit.paste() == one
        print("PASS Viewer A -> Host B -> Host A; final Viewer paste is A", flush=True)
        check("Viewer", one, "explicit-recopy")
        check("Host", one, "explicit-recopy")
        large = ("多行文本🙂\n" * 7000)
        check("Viewer", large, "large")
        check("Host", large, "large-recopy")
        if args.backend == "windows":
            command("disconnect")
            expect("HOST_STOPPED")
        else:
            user.PostMessageW(video, 0x0010, 0, 0)
        assert viewer.wait(timeout=15) == 0
        assert events.snapshot() == expected_events, "Late clipboard traffic"
        # Leave the editor running: changes on either side must now stay local.
        offline = "Windows 已断开的对照"
        edit.copy(offline)
        time.sleep(1)
        assert host_digest() == hashlib.sha256(large.encode()).hexdigest()
        command("copy", text="Host 已断开的对照")
        expect("COPIED")
        time.sleep(1)
        assert edit.paste() == offline
        print("PASS clipboard isolation in both directions after disconnect", flush=True)
        command("done")
        print(expect("IDLE "), flush=True)
        assert peer.wait(timeout=15) == 0
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS disconnected and code revoked", flush=True)


if __name__ == "__main__":
    main()
