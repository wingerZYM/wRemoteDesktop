"""Windows Viewer ↔ Linux Host chat, input isolation and on-disk file checks."""
import argparse
from contextlib import ExitStack
import ctypes
from ctypes import wintypes
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import time

from signaling_fixture import broker, post
from verify_apps import user
from verify_conversation import MESSAGE, REPLY, WindowsViewer, line_reader, stop, value


def click_chooser_primary(viewer, coordinates):
    width, height, x, y = coordinates
    assert 0 <= x < width and 0 <= y < height
    user.SendMessageW(viewer.panel, 0x0010, 0, 0)  # WM_CLOSE
    viewer.canvas_key()  # focus the remote canvas
    rect = wintypes.RECT()
    assert user.GetClientRect(viewer.video, ctypes.byref(rect))
    scale = min(1, rect.right / width, rect.bottom / height)
    px = round((rect.right - width * scale) / 2 + x * scale)
    py = round((rect.bottom - height * scale) / 2 + y * scale)
    point = px | (py << 16)
    for message, keys in ((0x0200, 0), (0x0201, 1), (0x0202, 0)):
        user.SendMessageW(viewer.video, message, keys, point)
        time.sleep(.08)
    print(f"REMOTE_CLICK Host primary button ({x}, {y}) via Viewer ({px}, {py})", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--signaling-bin", type=Path, required=True)
    parser.add_argument("--address", required=True)
    parser.add_argument("--wayland", action="store_true", help="Also exercise the Wayland file confirmation")
    parser.add_argument("peer", nargs=argparse.REMAINDER, help="Command starting linux_host_x11_peer.py")
    args = parser.parse_args()
    if not args.peer:
        parser.error("specify a Linux Host peer command on a dedicated desktop")
    with ExitStack() as stack:
        directory = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        profile = stack.enter_context(broker(args.signaling_bin, directory, options=(
            "--listen-address=" + args.address, "--advertise-host=" + args.address)))

        def launch(cmd):
            child = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            stack.callback(stop, child)
            return child, line_reader(child)

        def send(pipe, message):
            pipe.stdin.write((message + "\n").encode("utf8"))
            pipe.stdin.flush()

        peer, expect = launch(args.peer)

        def command(op, **fields):
            send(peer, json.dumps(dict(op=op, **fields)))

        def notice(prefix):
            print(expect(prefix, 240), flush=True)

        send(peer, profile.read_text().strip())
        code = expect("CODE ").split()[1]
        proc, lines = launch([args.viewer, "--role=viewer", "--desktop-session", "--signaling-config=" + str(profile)])
        send(proc, code)
        notice("PROMPT ")
        send(peer, "conversation")
        notice("CHAT_TEST_READY")
        viewer = WindowsViewer(proc, lines, directory)
        command("probe")
        notice("PROBE_READY")
        time.sleep(2.5)
        for attempt in range(10):
            viewer.canvas_key()
            time.sleep(0.5)
            command("f8")
            if int(expect("F8 ").split()[1]) > 0:
                break
        else:
            raise RuntimeError("No F8 from the remote canvas reached Linux")
        viewer.panel_key()
        time.sleep(1)
        command("f8")
        assert expect("F8 ") == "F8 0", "Linux received F8 from the chat editor"
        print("PASS F8 reached Linux from canvas and was isolated in chat", flush=True)
        viewer.send()
        command("incoming")
        notice("HOST_OPEN")
        command("reply", message=MESSAGE, reply=REPLY)
        notice("HOST_REPLY")
        notice("TEXT_OK")
        viewer.received()
        print("PASS Chinese text and delivery receipts both ways", flush=True)

        def verify_local_file_action(direction):
            coords = list(map(int, expect("PICK_POINT ", 180).split()[1:]))
            notice("PICK_READY " + direction)
            click_chooser_primary(viewer, coords)
            time.sleep(.7)
            send(peer, "check-picker")
            notice("PICK_BLOCKED " + direction)
            notice("REVIEW_READY " + direction)
            viewer.canvas_key()
            scan = user.MapVirtualKeyW(0x7b, 0) << 16
            user.SendMessageW(viewer.video, 0x0100, 0x7b, scan | 1)
            user.SendMessageW(viewer.video, 0x0101, 0x7b, scan | 0xc0000001)
            time.sleep(.7)
            send(peer, "check-review")
            notice("REVIEW_BLOCKED " + direction)
            # Restore the Windows panel for receipts and the reverse transfer.
            user.SendMessageW(viewer.video, 0x0111, 702, 0)

        source = directory / "客服样本.bin"
        source.write_bytes(hashlib.shake_256(b"viewer fixture").digest(512017))
        viewer.offer(source)
        command("receive")
        notice("HOST_ACCEPT")
        if args.wayland:
            verify_local_file_action("save")
        else:
            notice("PICK_READY save")
        incoming = expect("SAVED ", 240).split()[1]
        assert incoming == hashlib.sha256(source.read_bytes()).hexdigest()
        viewer.saved()
        print("PASS Windows to Linux SHA256", incoming, flush=True)

        command("offer")
        notice("HOST_OFFER")
        if args.wayland:
            notice("LOCATION ")
        if args.wayland:
            verify_local_file_action("send")
        else:
            notice("PICK_READY send")
        outgoing = expect("OFFERED ", 240).split()[1]
        saved = directory / "客服收到.bin"
        viewer.accept(saved)
        command("receipt")
        notice("RECEIPT")
        data = saved.read_bytes()
        assert data == hashlib.shake_256(b"host fixture").digest(731033)
        assert hashlib.sha256(data).hexdigest() == outgoing
        print("PASS Linux to Windows SHA256", outgoing, flush=True)
        assert "客户样本.bin" in value(viewer.panel, 2311)
        user.PostMessageW(viewer.video, 0x0010, 0, 0)
        command("done")
        notice("IDLE ")
        assert proc.wait(timeout=15) == 0 and peer.wait(timeout=15) == 0
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS disconnected and code revoked", flush=True)


if __name__ == "__main__":
    main()
