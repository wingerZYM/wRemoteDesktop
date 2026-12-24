"""Check clipboard and file permissions across two private Xvfb displays."""
import argparse
from contextlib import ExitStack
import hashlib
import itertools
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import uuid

from linux_endurance import confirm, report
from verify_linux_calls import Channel, input_probe
from verify_linux_shell import Atspi, conversation_text, descendants, wait, window_for_pid
from verify_linux_soak import broker, environment, isolate


def profile(directory, mode, files=True, *, legacy=False):
    path = directory / "wRD" / "settings.json"
    path.parent.mkdir(parents=True, mode=0o700)
    # A legacy peer must use its defaults, without a new settings file.
    if not legacy:
        path.write_text(json.dumps({
            "schemaVersion": 1, "language": "zh-CN", "chat": {"openOnMessage": False},
            "privacy": {"textClipboard": mode, "fileTransfer": files},
        }))
    env = dict(os.environ, **environment(directory))
    env.pop("AT_SPI_BUS_ADDRESS", None)
    return env


def connect(stack, args, directory, host_env, viewer_env, peer):
    stack.enter_context(broker(args.signaling_bin.resolve(), directory))
    config = directory / "signaling.conf"
    binary = args.bin.resolve() / "wRemoteDesktop"
    host = Channel(stack, [binary, "--desktop-session", "--role=host",
                           f"--signaling-config={config}"], host_env)
    code = host.expect("READY ")
    viewer = Channel(stack, ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24 -nolisten tcp",
                             "dbus-run-session", "--", sys.executable, "-Bu", *peer,
                             args.peer_bin.resolve() / "wRemoteDesktop", config], viewer_env)
    viewer.send(code[6:])
    pid = host.process.pid
    prompt = wait(lambda: window_for_pid(pid, "远程协助 · 共享请求"), "Missing local prompt")
    confirm(prompt, pid, binary, "允许共享")
    viewer.expect("FIRST_FRAME ")
    return host, viewer


def verify(args, directory, local, remote):
    from gi.repository import Gdk, GLib, Gtk
    from linux_clipboard_peer import ClipboardProbe
    clipboard = Gtk.Clipboard.get(Gdk.SELECTION_CLIPBOARD)
    probe = ClipboardProbe()
    with ExitStack() as stack:
        stack.callback(probe.owner.destroy)
        host, viewer = connect(
            stack, args, directory,
            profile(directory / "host", local, legacy=args.legacy_side == "host"),
            profile(directory / "viewer", remote, legacy=args.legacy_side == "viewer"),
            [Path(__file__).with_name("linux_clipboard_peer.py")])

        def digest():
            viewer.send(json.dumps(dict(op="digest")))
            return viewer.expect("DIGEST ").split()[1]

        def check(read, original, changed, allowed):
            deadline = time.monotonic() + (6 if allowed else 1.25)
            while time.monotonic() < deadline:
                while GLib.MainContext.default().iteration(False):
                    pass
                value = read()
                if allowed and value == changed:
                    return
                assert value == original, (local, remote, "unexpected clipboard change")
                time.sleep(.05)
            assert not allowed, (local, remote, "allowed text was not delivered")

        original = digest()
        text = "共享方中文 " + uuid.uuid4().hex
        probe.copy(text)
        check(digest, original, hashlib.sha256(text.encode()).hexdigest(),
              local in ("both", "send") and remote in ("both", "receive"))
        # Only the peer was polled above. A local read cannot be caused by
        # our digest check. Prove the probe works even when the peer refuses.
        host_reads = probe.reads
        assert bool(host_reads) == (local in ("both", "send")), (
            local, remote, "Host local reads", host_reads)
        reply = "协助方中文 " + uuid.uuid4().hex
        viewer.send(json.dumps(dict(op="probe", text=reply)))
        viewer.expect("ACK")
        check(clipboard.wait_for_text, text, reply,
              remote in ("both", "send") and local in ("both", "receive"))
        viewer.send(json.dumps(dict(op="reads")))
        reads = int(viewer.expect("ACK reads ").split()[2])
        assert bool(reads) == (remote in ("both", "send")), (
            local, remote, "Viewer local reads", reads)
        assert host.process.poll() is None and viewer.process.poll() is None
        return dict(host_reads=host_reads, viewer_reads=reads)


def conversation(args, directory, local, remote):
    from linux_file_picker import chooser_for_pid
    from verify_linux_host_launcher import control
    with ExitStack() as stack:
        host, viewer = connect(
            stack, args, directory,
            profile(directory / "host", "off", local, legacy=args.legacy_side == "host"),
            profile(directory / "viewer", "off", remote, legacy=args.legacy_side == "viewer"),
            [Path(__file__).with_name("verify_linux_calls.py"), "--viewer"])
        pid = host.process.pid
        input_probe(stack, viewer)(False)

        def command(op, **values):
            viewer.send(json.dumps(dict(op=op, **values)))
            assert viewer.expect("ACK ") == "ACK " + op

        message = "文件权限不影响聊天"
        command("send", text=message, sequence=1)
        if args.legacy_side != "host":
            wait(lambda: "CHAT_READY 1" in host.status, "Missing unread notice")
            hidden = window_for_pid(pid, "会话沟通")
            assert not hidden or not hidden.get_state_set().contains(Atspi.StateType.SHOWING)
            host.send("C")  # The launcher opens the Host panel on demand.
        panel = wait(lambda: window_for_pid(pid, "会话沟通"), "Missing Host panel")

        def history():
            return conversation_text(next((n for n in descendants(panel)
                                           if n.get_name() == "会话记录"), None))

        def button(name):
            return control(panel, Atspi.Role.PUSH_BUTTON, name)

        def send_enabled():
            action = wait(lambda: button("发送文件…"), "Missing Host file action")
            return action.get_state_set().contains(Atspi.StateType.SENSITIVE)

        wait(lambda: message in history(), "Missing chat at Host")
        allowed = local and remote
        command("file_button", enabled=allowed, try_disabled=not allowed)
        assert send_enabled() == allowed
        assert ("HOST_FILE_READY" in host.status) == allowed
        if allowed:
            source = directory / "viewer" / "权限测试.bin"
            source.write_bytes(hashlib.shake_256(b"file permissions").digest(512017))
            command("offer", path=str(source))
            metadata = f"{source.name}\n{source.stat().st_size} 字节"
            wait(lambda: metadata in history() and button("选择保存位置…") and button("拒绝"),
                 "Host did not request a local file decision")
            assert not send_enabled()
            assert not chooser_for_pid(pid, "接收文件 · 请选择一个新文件名")
            # Never act on the Host's local-only approval controls.
            command("withdraw")
            wait(lambda: "已取消" in history() and not button("选择保存位置…") and
                 not button("拒绝") and send_enabled(), "Host did not clear the withdrawn offer")
            assert not list((directory / "host").rglob(source.name))
            command("file_button", enabled=True)
        else:
            assert not button("选择保存位置…") and not button("拒绝")
        followup = "文件操作后仍可发送文字"
        command("send", text=followup, sequence=2)
        wait(lambda: followup in history(), "Missing second chat at Host")
        if not allowed:
            command("file_button", enabled=False)
            assert not send_enabled()
            assert not any(s.startswith("HOST_FILE_") for s in host.status)
        command("disconnect")
        return dict(chat_receipts=2, offer="withdrawn" if allowed else "disabled")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("--bin", "--peer-bin", "--signaling-bin"):
        parser.add_argument(flag, type=Path, required=True)
    parser.add_argument("--legacy-side", choices=("host", "viewer"),
                        help="Side running a pre-2.3.9 build with default permissions")
    parser.add_argument("--only", choices=("clipboard", "files"))
    args = parser.parse_args()
    isolate()
    if args.legacy_side:
        versions = {}
        for role, directory in (("host", args.bin), ("viewer", args.peer_bin)):
            version = subprocess.check_output([directory.resolve() / "wRemoteDesktop", "--version"],
                                              text=True, timeout=5).strip().split()[-1]
            if (tuple(map(int, version.split("."))) < (2, 3, 9)) != (role == args.legacy_side):
                parser.error(f"Unexpected {role} version {version} for --legacy-side {args.legacy_side}")
            versions[role] = version
        report("versions", **versions)

    def pairs(choices, default):
        return itertools.product((default,) if args.legacy_side == "host" else choices,
                                 (default,) if args.legacy_side == "viewer" else choices)

    with tempfile.TemporaryDirectory(prefix="wrd-privacy-") as root:
        os.environ.update(environment(root))
        import gi
        gi.require_version("Gtk", "3.0")
        gi.require_version("Gdk", "3.0")
        from gi.repository import Gtk
        Gtk.init([])
        Atspi.init()
        if args.only != "files":
            for local, remote in pairs(("both", "send", "receive", "off"), "both"):
                with tempfile.TemporaryDirectory(dir=root) as tmp:
                    counts = verify(args, Path(tmp), local, remote)
                    report("passed", host=local, viewer=remote, **counts)
        if args.only != "clipboard":
            for local, remote in pairs((False, True), True):
                with tempfile.TemporaryDirectory(dir=root) as tmp:
                    checks = conversation(args, Path(tmp), local, remote)
                    report("conversation", host=local, viewer=remote, **checks)
        report("complete")


if __name__ == "__main__":
    main()
