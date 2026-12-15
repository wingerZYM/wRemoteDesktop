"""Real cross-build calls, ordered chat receipts and moving/idle video on two Xvfb displays."""
import argparse
from contextlib import ExitStack
import hashlib
import json
import os
from pathlib import Path
import queue
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time

from verify_linux_shell import Atspi, conversation_text, descendants, wait, window_for_pid
from verify_linux_host_launcher import click
from verify_linux_soak import (broker, environment, isolate, report, require_virtual_display,
                               resources)
from verify_mac_host import check_video_limits


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


class Channel:
    def __init__(self, stack, command, env, *, capture=False):
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        env=env, stderr=subprocess.DEVNULL, start_new_session=True)
        self.peer = threading.Event()
        self.events = queue.Queue()
        self.status = []
        self.viewer_pid = None
        self.paint_samples = 0
        self.paint = []
        self.error = None
        self.trace = [] if capture else None
        self.samples = 0
        self.frames = 0
        self.thread = threading.Thread(target=self.read, daemon=True)
        self.thread.start()
        stack.callback(self.close)

    def read(self):
        try:
            self.consume()
        except (ValueError, OSError) as exc:
            self.error = exc
        finally:
            self.events.put("EOF")

    def consume(self):
        for raw in self.process.stdout:
            line = raw.decode("utf-8", "replace").strip()
            if self.trace is not None and line.startswith(("VIDEO_LIMIT ", "VIDEO_SAMPLE ")):
                self.trace.append(raw)
            if line.startswith(("READY ", "ACK ", "FIRST_FRAME ")):
                self.events.put(line)
            elif line.startswith("VIEWER_PID "):
                self.viewer_pid = int(line.split()[1])
            elif line in ("DISCONNECTED", "CONNECTION_FAILED"):
                self.events.put("DISCONNECTED")
            elif line == "PAINT":
                self.paint_samples += 1
            elif line.startswith("DIAG ") and self.trace is not None:
                if "peer_age_ms" in line:
                    self.peer.set()
                diag = json.loads(line[5:])
                if "paint_fps" in diag:
                    rate = float(diag["paint_fps"])
                    self.paint.append((time.monotonic(), rate))
                    self.paint_samples += int(rate > 0)
            elif line == "PEER_READY" or (line.startswith("DIAG ") and "peer_age_ms" in line):
                self.peer.set()
            elif line.startswith(("VIDEO_LIMIT ", "VIDEO_SENDER_LIMIT ", "ICE_SELECTED ")):
                self.status.append(line)
            elif line.startswith("VIDEO_SAMPLE "):
                self.samples += 1
                self.frames += int(json.loads(line[13:]).get("encoded_frames", 0))

    def expect(self, prefix):
        line = self.events.get(timeout=35)
        if not line.startswith(prefix):
            raise RuntimeError("Expected " + prefix)
        return line

    def send(self, line):
        self.process.stdin.write((line + "\n").encode())
        self.process.stdin.flush()

    def close(self):
        try:
            self.process.stdin.close()
            self.process.wait(timeout=5)
        except (OSError, subprocess.TimeoutExpired):
            stop(self.process)
        self.thread.join(timeout=3)
        if self.thread.is_alive():
            # A wrapper may have exited while a grandchild still owns the pipe.
            try:
                os.killpg(self.process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            self.thread.join(timeout=3)
        if self.thread.is_alive():
            raise RuntimeError("Session pipe did not close")
        self.process.stdout.close()
        if self.error:
            raise RuntimeError("Malformed client diagnostics") from self.error


def motion(Gtk, host, viewer, seconds):
    # Synthetic text only. Alternate 20 seconds of motion and 10 of idle.
    window = Gtk.Window(title="wRD motion fixture")
    label = Gtk.Label()
    window.add(label)
    window.fullscreen()
    window.show_all()
    start = time.monotonic()
    phase = None
    initial_frames = host.frames
    try:
        while True:
            elapsed = time.monotonic() - start
            if elapsed >= seconds:
                break
            if host.process.poll() is not None or viewer.process.poll() is not None:
                raise RuntimeError("Peer exited during motion")
            moving = elapsed % 30 < 20
            if phase != moving:
                if phase and host.frames == initial_frames:
                    raise RuntimeError("No encoded frames during motion")
                initial_frames = host.frames
                phase = moving
                report("motion", seconds=int(elapsed), moving=moving, frames=host.frames,
                       host=resources(host.process.pid), viewer=resources(viewer.viewer_pid) if viewer.viewer_pid else None,
                       paint_samples=viewer.paint_samples)
            if moving:
                label.set_text("\n".join(f"{int(elapsed * 15) + i:07} " + "wRD 中文 0123456789 " * 6
                                         for i in range(36)))
            while Gtk.events_pending():
                Gtk.main_iteration()
            time.sleep(.06 if moving else .2)
    finally:
        window.destroy()
    return start


def call(directory, first, second, args):
    from gi.repository import Gtk
    from linux_host_chat_peer import control

    with ExitStack() as stack:
        stack.enter_context(broker(args.signaling_bin.resolve(), directory))
        profile = directory / "signaling.conf"
        command = [first, "--desktop-session", "--role=host", f"--signaling-config={profile}"]
        host = Channel(stack, command, os.environ.copy())
        ready = host.expect("READY ")
        assert re.fullmatch(r"READY [0-9]{12}", ready)
        other = directory / "peer"
        other.mkdir(mode=0o700)
        env = dict(os.environ, **environment(other))
        env.pop("AT_SPI_BUS_ADDRESS", None)
        viewer = Channel(stack, ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24 -nolisten tcp",
                                 "dbus-run-session", "--", sys.executable, "-Bu", __file__,
                                 "--viewer", second, profile], env)
        viewer.send(ready[6:])
        pid = host.process.pid
        click(wait(lambda: window_for_pid(pid, "远程协助 · 共享请求"), "No prompt"), "允许共享")
        viewer.expect("FIRST_FRAME ")
        if not host.peer.wait(5) or not viewer.peer.wait(5):
            raise RuntimeError("Missing peer diagnostics")
        check_video_limits(host.status, viewer.status)
        assert all(any(x.startswith("ICE_SELECTED ") and "local=relay" not in x
                       for x in side.status) for side in (host, viewer))

        def history():
            panel = window_for_pid(pid, "会话沟通")
            return conversation_text(control(descendants(panel), "会话记录")) if panel else ""

        expected = []
        if args.motion:
            motion(Gtk, host, viewer, args.motion)
            if args.motion >= 30:
                assert viewer.paint_samples > 0
        for n in range(1, args.messages + 1):
            message = ("跨版本中文消息" if n % 2 else "ascii-message") + f"[{n:03}]"
            expected.append(message)
            viewer.send(json.dumps(dict(op="send", text=message, sequence=n)))
            assert viewer.expect("ACK ") == "ACK send"
            wait(lambda: message in history(), "Missing host message")
            text = history()
            positions = [text.index(item) for item in expected]
            assert positions == sorted(positions) and text.count(message) == 1
        return dict(messages=len(expected), samples=host.samples, frames=host.frames)


def main():
    if sys.argv[1:2] == ["--viewer"]:
        require_virtual_display()
        from linux_conversation_peer import main as viewer
        viewer(*sys.argv[2:], monitor=True)
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--peer-bin", type=Path, required=True)
    parser.add_argument("--signaling-bin", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=1, help="Repetitions per direction")
    parser.add_argument("--messages", type=int, default=6, help="0 for channel-only checks")
    parser.add_argument("--motion", type=int, default=0, help="Seconds of synthetic motion per session")
    parser.add_argument("--one-way", action="store_true")
    args = parser.parse_args()
    if args.rounds < 1 or not 0 <= args.messages <= 100 or args.motion < 0:
        parser.error("Bad rounds, message count or duration")
    isolate()
    with tempfile.TemporaryDirectory(prefix="wrd-calls-") as tmp:
        os.environ.update(environment(tmp))
        import gi
        gi.require_version("Gtk", "3.0")
        gi.require_version("Gdk", "3.0")
        from gi.repository import Gtk
        Gtk.init([])
        Atspi.init()
        clients = [x.resolve() / "wRemoteDesktop" for x in (args.bin, args.peer_bin)]
        report("start", directions=1 if args.one_way else 2, motion=args.motion, binaries=[hashlib.sha256(p.read_bytes()).hexdigest() for p in clients],
               rounds=args.rounds, messages=args.messages)
        for n in range(args.rounds):
            for i in range(1 if args.one_way else 2):
                with tempfile.TemporaryDirectory(dir=tmp) as state:
                    try:
                        result = call(Path(state), clients[i], clients[1-i], args)
                        report("passed", round=n + 1, host_index=i, **result)
                    except Exception as exc:
                        report("failed", round=n + 1, host_index=i, error=type(exc).__name__)
                        raise
        report("complete")


if __name__ == "__main__":
    main()
