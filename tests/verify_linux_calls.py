"""Real cross-build calls, ordered chat receipts and moving/idle video on two Xvfb displays."""
import argparse
from contextlib import ExitStack, contextmanager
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
from linux_endurance import TimedSession, confirm, report, require_virtual_display, resources
from session_endurance import add_options, configure_reminder, settings
from verify_linux_soak import broker, environment, isolate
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
    def __init__(self, stack, command, env, *, capture=False, guard=None):
        self.guard = guard
        if guard:
            guard()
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
            if line == "ACK" or line.startswith(("READY ", "ACK ", "FIRST_FRAME ", "DIGEST ")):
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
            elif line.startswith(("VIDEO_LIMIT ", "VIDEO_SENDER_LIMIT ", "ICE_SELECTED ",
                                  "VIDEO_DECODER ",
                                  "ICE_RESOLVED ", "VIDEO_VEA_FALLBACK ", "VIDEO_ENCODER_FALLBACK ",
                                  "HOST_FILE_", "CHAT_READY ", "AUDIO_")):
                self.status.append(line)
            elif line.startswith("VIDEO_SAMPLE "):
                self.samples += 1
                self.frames += int(json.loads(line[13:]).get("encoded_frames", 0))

    def expect(self, prefix):
        deadline = time.monotonic() + 35
        while True:
            if self.guard:
                self.guard()
            try:
                line = self.events.get(timeout=.25 if self.guard else 35)
                break
            except queue.Empty:
                if not self.guard or time.monotonic() >= deadline:
                    raise
        if not line.startswith(prefix):
            raise RuntimeError("Expected " + prefix)
        return line

    def send(self, line):
        if self.guard:
            self.guard()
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


def motion(Gtk, host, viewer, seconds, session=None):
    # Synthetic text only. Alternate 20 seconds of motion and 10 of idle.
    window = Gtk.Window(title="wRD motion fixture")
    label = Gtk.Label()
    window.add(label)
    window.fullscreen()
    window.show_all()
    start = session.start if session else time.monotonic()
    phase = None
    initial_frames = host.frames
    initial_paints = viewer.paint_samples
    try:
        while True:
            if session:
                session.tick()
            elapsed = time.monotonic() - start
            if host.process.poll() is not None or viewer.process.poll() is not None:
                raise RuntimeError("Peer exited during motion")
            moving = elapsed % 30 < 20
            if phase != moving:
                if phase and host.frames == initial_frames:
                    raise RuntimeError("No encoded frames during motion")
                if session and phase:
                    if viewer.paint_samples == initial_paints:
                        raise RuntimeError("No Viewer painting during motion")
                    session.log("motion_segment", encoded=host.frames - initial_frames,
                                painted=viewer.paint_samples - initial_paints)
                initial_frames = host.frames
                initial_paints = viewer.paint_samples
                phase = moving
                if not session:
                    report("motion", seconds=int(elapsed), moving=moving, frames=host.frames,
                           host=resources(host.process.pid), viewer=resources(viewer.viewer_pid) if viewer.viewer_pid else None,
                           paint_samples=viewer.paint_samples)
            if elapsed >= seconds:
                break
            if moving:
                label.set_text("\n".join(f"{int(elapsed * 15) + i:07} " + "wRD 中文 0123456789 " * 6
                                         for i in range(36)))
            while Gtk.events_pending():
                Gtk.main_iteration()
            time.sleep(.06 if moving else .2)
    finally:
        window.destroy()
    return start


def input_probe(stack, viewer):
    from linux_host_chat_peer import F8Probe
    probe = F8Probe()
    stack.callback(probe.close)

    def check(blocked):
        require_virtual_display()
        for _ in range(2 if blocked else 4):
            probe.presses()
            viewer.send(json.dumps(dict(op="canvas_key")))
            assert viewer.expect("ACK ") == "ACK canvas_key"
            time.sleep(.65)
            if probe.presses():
                if blocked:
                    raise RuntimeError("Remote input reached Host during local confirmation")
                return
        if not blocked:
            raise RuntimeError("Remote input did not reach Host")

    return check


class PendingFile:
    """Offer one synthetic file. Only the Viewer may withdraw it."""

    def __init__(self, viewer, pid, directory):
        self.viewer = viewer
        self.pid = pid
        self.source = directory / "续期重叠.bin"
        self.source.write_bytes(hashlib.shake_256(b"overlap").digest(512017))
        self.metadata = f"{self.source.name}\n{self.source.stat().st_size} 字节"

    def command(self, op, **params):
        self.viewer.send(json.dumps(dict(op=op, **params)))
        assert self.viewer.expect("ACK ") == "ACK " + op

    def matches(self, pending):
        from linux_file_picker import chooser_for_pid
        from verify_linux_host_launcher import control

        panel = window_for_pid(self.pid, "会话沟通")
        if not panel:
            return False
        history = conversation_text(next((n for n in descendants(panel)
                                          if n.get_name() == "会话记录"), None))
        if self.metadata not in history or ("等待接收" if pending else "已取消") not in history:
            return False
        for label in ("选择保存位置…", "拒绝"):
            if bool(control(panel, Atspi.Role.PUSH_BUTTON, label)) != pending:
                return False
        send = control(panel, Atspi.Role.PUSH_BUTTON, "发送文件…")
        if not send or send.get_state_set().contains(Atspi.StateType.SENSITIVE) == pending:
            return False
        assert not chooser_for_pid(self.pid, "接收文件 · 请选择一个新文件名")
        return True

    def verify(self):
        wait(lambda: self.matches(True), "Host lost the pending file decision")
        self.check_disk()

    def offer(self):
        require_virtual_display()
        self.command("file_button", enabled=True)
        self.command("offer", path=str(self.source))
        self.verify()
        self.command("file_button", enabled=False)

    def withdraw(self):
        self.command("withdraw")
        wait(lambda: self.matches(False), "Host did not clear the withdrawn offer")
        self.command("file_button", enabled=True)

    def check_disk(self):
        assert list(Path.home().rglob(self.source.name)) == [self.source]


def finish_call(session, host, viewer):
    op = "wait_exit" if session.expire else "disconnect"
    if not session.expire:
        session.log("disconnect_requested")
    viewer.send(json.dumps(dict(op=op)))
    assert viewer.expect("ACK ") == "ACK " + op
    assert host.process.wait(timeout=20) == 0
    assert not Path(f"/proc/{viewer.viewer_pid}").exists()
    viewer.process.stdin.close()
    assert viewer.process.wait(timeout=10) == 0
    session.log("reaped")


def configure_viewer(other, args):
    playback = getattr(args, "playback", None)
    if args.receive_mbps or args.prefer_codec or playback in ("on", "off"):
        viewer = {"receiveLimitBps": args.receive_mbps * 1000000 if args.receive_mbps else None}
        if args.prefer_codec == "vp9":
            viewer["preferVp9"] = True
        else:
            viewer["codecPreference"] = args.prefer_codec or "auto"
        if playback in ("on", "off"):
            viewer["playAudio"] = playback == "on"
        settings_dir = other / "wRD"
        settings_dir.mkdir(mode=0o700)
        (settings_dir / "settings.json").write_text(json.dumps({
            "schemaVersion": 1, "language": "zh-CN",
            "viewer": viewer
        }))


@contextmanager
def connected(directory, first, second, args, *, guard=None):
    with ExitStack() as stack:
        stack.enter_context(broker(args.signaling_bin.resolve(), directory))
        profile = directory / "signaling.conf"
        command = [first, "--desktop-session", "--role=host", f"--signaling-config={profile}"]
        host = Channel(stack, command, os.environ.copy(), guard=guard)
        ready = host.expect("READY ")
        assert re.fullmatch(r"READY [0-9]{12}", ready)
        other = directory / "peer"
        other.mkdir(mode=0o700)
        configure_viewer(other, args)
        env = dict(os.environ, **environment(other))
        env.pop("AT_SPI_BUS_ADDRESS", None)
        viewer = Channel(stack, ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24 -nolisten tcp",
                                 "dbus-run-session", "--", sys.executable, "-Bu", __file__,
                                 "--viewer", second, profile], env, guard=guard)
        viewer.send(ready[6:])
        pid = host.process.pid
        dialog = wait(lambda: window_for_pid(pid, "远程协助 · 共享请求"), "No prompt")
        confirm(dialog, pid, first, "允许共享", guard=guard)
        viewer.expect("FIRST_FRAME ")
        start = time.monotonic()
        if not host.peer.wait(5) or not viewer.peer.wait(5):
            raise RuntimeError("Missing peer diagnostics")
        if args.receive_mbps:
            expected = f"VIDEO_SENDER_LIMIT max={args.receive_mbps * 1000000} ok=1"
            try:
                wait(lambda: expected in host.status, "Viewer receive limit was not negotiated")
            except RuntimeError:
                print([line for line in host.status if line.startswith("VIDEO_")], file=sys.stderr)
                raise
        check_video_limits(host.status, viewer.status)
        assert all(any(x.startswith("ICE_SELECTED ") and "local=relay" not in x
                       for x in side.status) for side in (host, viewer))
        yield stack, host, viewer, start


def call(directory, first, second, args, number, index):
    from gi.repository import Gtk
    from linux_host_chat_peer import control

    with connected(directory, first, second, args) as (stack, host, viewer, start):
        pid = host.process.pid
        other = directory / "peer"

        def history():
            panel = window_for_pid(pid, "会话沟通")
            return conversation_text(control(descendants(panel), "会话记录")) if panel else ""

        expected = []
        session = None
        if args.plan:
            assert viewer.viewer_pid
            offer = PendingFile(viewer, pid, other) if args.file_overlap else None
            session = TimedSession(args, number, index, pid, viewer.viewer_pid, first, start,
                                   check_input=input_probe(stack, viewer), file_offer=offer)
            if args.motion:
                motion(Gtk, host, viewer, args.motion, session)
                session.finish()
            else:
                session.hold(lambda: host.process.poll() is not None)
        for n in range(1, args.messages + 1):
            message = ("跨版本中文消息" if n % 2 else "ascii-message") + f"[{n:03}]"
            expected.append(message)
            viewer.send(json.dumps(dict(op="send", text=message, sequence=n)))
            assert viewer.expect("ACK ") == "ACK send"
            wait(lambda: message in history(), "Missing host message")
            text = history()
            positions = [text.index(item) for item in expected]
            assert positions == sorted(positions) and text.count(message) == 1
            if session:
                session.log("receipt", sequence=n)
        if session:
            finish_call(session, host, viewer)
            if offer:
                offer.check_disk()
                session.log("file_not_saved")
        result = dict(messages=len(expected), samples=host.samples, frames=host.frames)
        if args.playback:
            # The Viewer can advertise a capability, never start Host capture.
            status = "AUDIO_UNAVAILABLE" if args.playback == "off" else "AUDIO_READY"
            wait(lambda: status in host.status, f"Missing {status}")
            result["audio"] = [line for line in host.status if line.startswith("AUDIO_")]
            assert result["audio"] == [status], result["audio"]
        return result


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
    parser.add_argument("--messages", type=int, help="Default 6, or 0 for expiry")
    add_options(parser, direct=True)
    parser.add_argument("--one-way", action="store_true")
    parser.add_argument("--receive-mbps", type=int, choices=(2, 5, 10, 20),
                        help="Test a saved receive limit on a direct loopback connection")
    parser.add_argument("--playback", choices=("default", "on", "off"),
                        help="Check Viewer audio capability without opening a Host device")
    parser.add_argument("--prefer-codec", choices=("av1", "h264", "vp9"),
                        help="Check that a stored codec preference still permits a first frame")
    args = parser.parse_args()
    if args.messages is None:
        args.messages = 0 if args.expire else 6
    args.plan = settings(parser, args)
    if args.rounds < 1:
        parser.error("Use positive rounds")
    isolate()
    with tempfile.TemporaryDirectory(prefix="wrd-calls-") as tmp:
        os.environ.update(environment(tmp))
        configure_reminder(tmp, args.reminder_minutes)
        import gi
        gi.require_version("Gtk", "3.0")
        gi.require_version("Gdk", "3.0")
        from gi.repository import Gtk
        Gtk.init([])
        Atspi.init()
        clients = [x.resolve() / "wRemoteDesktop" for x in (args.bin, args.peer_bin)]
        report("start", **args.plan, directions=1 if args.one_way else 2, motion=args.motion,
               hold=args.hold, binaries=[hashlib.sha256(p.read_bytes()).hexdigest() for p in clients],
               rounds=args.rounds, messages=args.messages, playback=args.playback)
        for n in range(args.rounds):
            for i in range(1 if args.one_way else 2):
                with tempfile.TemporaryDirectory(dir=tmp) as state:
                    try:
                        result = call(Path(state), clients[i], clients[1-i], args, n + 1, i)
                        report("passed", round=n + 1, host_index=i, **result)
                    except Exception as exc:
                        report("failed", round=n + 1, host_index=i, error=type(exc).__name__)
                        raise
        report("complete")


if __name__ == "__main__":
    main()
