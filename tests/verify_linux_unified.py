"""Check the unified Linux client and real local consent on an isolated Xvfb."""
import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

from signaling_fixture import post
from verify_linux_host_launcher import click, control, status
from verify_linux_shell import Atspi, descendants, wait, window, window_for_pid
from verify_linux_signaling import running
from verify_product_version import product_version


def children(pid):
    return Path(f"/proc/{pid}/task/{pid}/children").read_text().split()


def session(root, binary, role, secret=None):
    pid = root.get_process_id()
    child, = wait(lambda: children(pid), "Missing session child")
    path = Path("/proc") / child
    assert (path / "exe").samefile(binary)
    cmd = (path / "cmdline").read_bytes().split(b"\0")
    assert b"--desktop-session" in cmd and f"--role={role}".encode() in cmd
    assert not secret or secret.encode() not in b" ".join(cmd)
    return int(child)


def home(root):
    wait(lambda: control(root, Atspi.Role.PUSH_BUTTON, "生成协助码"), "Home did not open")
    assert control(root, Atspi.Role.PUSH_BUTTON, "连接对方")
    assert not children(root.get_process_id())
    assert not control(root, Atspi.Role.PUSH_BUTTON, "复制协助码")


@contextmanager
def client(binary, profile, *, stderr=None, flags=()):
    process = subprocess.Popen([binary, f"--signaling-config={profile}", *flags],
                               stderr=stderr)
    try:
        root = wait(lambda: window(process, "wRemoteDesktop"), "No unified launcher")
        home(root)
        yield root
    finally:
        process.terminate()
        process.wait(timeout=10)


def get_code(root, binary, button="生成协助码"):
    click(root, button)
    status(root, "等待连接 · 协助码 5 分钟内有效，仅可使用一次")
    assert not control(root, Atspi.Role.PUSH_BUTTON, "连接对方")
    field = control(root, Atspi.Role.TEXT)
    assert field and not field.get_state_set().contains(Atspi.StateType.EDITABLE)
    text = Atspi.Text.get_text(field, 0, -1)
    assert re.fullmatch(r"[0-9]{4}( [0-9]{4}){2}", text)
    return text.replace(" ", ""), session(root, binary, "host")


def request(host, host_pid, viewer, binary, code):
    entry = control(viewer, Atspi.Role.TEXT)
    assert entry.set_text_contents(code)
    click(viewer, "连接对方")
    status(viewer, "等待对方确认共享。")
    status(host, "收到协助请求，等待本机确认。")
    assert not control(viewer, Atspi.Role.PUSH_BUTTON, "生成协助码")
    assert not control(host, Atspi.Role.PUSH_BUTTON, "复制协助码")
    viewer_pid = session(viewer, binary, "viewer", code)
    dialog = wait(lambda: window_for_pid(host_pid, "远程协助 · 共享请求"),
                  "Missing local confirmation")
    assert not any(n.get_name().startswith("已显示远程桌面") for n in descendants(viewer))
    return dialog, viewer_pid


def verify(binaries, peer, directory, signaling):
    binary, other = binaries / "wRemoteDesktop", peer / "wRemoteDesktop"
    assert subprocess.check_output([binary, "--version"], text=True).strip() == (
        "wRemoteDesktop " + product_version())
    for invalid in (["--desktop-session"], ["--role=invalid"],
                    ["--host-session", "--viewer-session"],
                    ["--role=host", "--first-frame"]):
        assert subprocess.run([binary, *invalid], timeout=3).returncode == 2
    profile = directory / "signaling.conf"
    broker = [signaling / "wRDSignaling", "--listen-address=127.0.0.1",
              "--advertise-host=127.0.0.1", "--port=0", "--allow-anonymous-hosts",
              f"--state-dir={directory}"]
    with running(broker), client(binary, profile) as a, client(other, profile) as b:
        assert control(a, Atspi.Role.TEXT).set_text_contents("123456789012")
        old, pid = get_code(a, binary)
        click(a, "复制协助码")
        wait(lambda: control(a, Atspi.Role.PUSH_BUTTON, "已复制"), "No copy feedback")
        code, host_pid = get_code(a, binary, "换一个码")
        assert code != old and host_pid != pid and post(profile, "/assist/claim", old)[0] == 404
        assert not Path(f"/proc/{pid}").exists()
        duplicate = subprocess.run([other, "--desktop-session", "--role=host",
                                    f"--signaling-config={profile}"],
                                   capture_output=True, text=True, timeout=8)
        assert duplicate.returncode and "DISPLAY_BUSY" in duplicate.stdout
        click(a, "停止协助")
        home(a)
        assert Atspi.Text.get_text(control(a, Atspi.Role.TEXT), 0, -1) == ""
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS idle home, exclusive display, renewal, stop and revocation", flush=True)

        code, host_pid = get_code(a, binary)
        dialog, _ = request(a, host_pid, b, other, code)
        click(dialog, "取消")
        status(a, "你已拒绝共享。")
        status(b, "对方已拒绝共享。")
        home(a)
        home(b)
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS refusal and same-window return", flush=True)

        code, host_pid = get_code(a, binary)
        _, viewer_pid = request(a, host_pid, b, other, code)
        click(b, "取消连接")
        status(b, "本次连接请求已取消。")
        home(a)
        home(b)
        assert not any(Path(f"/proc/{pid}").exists() for pid in [host_pid, viewer_pid])
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS viewer cancellation while waiting for local consent", flush=True)

        # Reverse roles using the same two launcher processes.
        code, host_pid = get_code(b, other)
        dialog, viewer_pid = request(b, host_pid, a, binary, code)
        click(dialog, "允许共享")
        wait(lambda: any(re.fullmatch(r"已显示远程桌面 [1-9]\d*x[1-9]\d*", n.get_name() or "")
                         for n in descendants(a)), "No desktop frame", 35)
        status(b, "本机正在共享")
        audio = control(b, Atspi.Role.CHECK_BOX, "共享此电脑的声音")
        assert audio and not audio.get_state_set().contains(Atspi.StateType.CHECKED)
        click(a, "断开连接")
        home(a)
        home(b)
        assert not any(Path(f"/proc/{pid}").exists() for pid in [host_pid, viewer_pid])
        assert post(profile, "/assist/claim", code)[0] == 404
        print("PASS reversed roles, approval, decoded frame, sound off, child cleanup", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--peer-bin", type=Path)
    parser.add_argument("--signaling-bin", type=Path, help="Directory with the test wRDSignaling")
    parser.add_argument("--isolated", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if not args.isolated:
        # The share prompt must only be exercised on this private virtual desktop.
        os.execvp("xvfb-run", ["xvfb-run", "-a", "-s", "-screen 0 1280x720x24 -nolisten tcp",
                               "dbus-run-session", "--", sys.executable, "-B", *sys.argv, "--isolated"])
    with TemporaryDirectory(prefix="wrd-unified-") as temp:
        os.environ.update(XDG_CONFIG_HOME=temp, HOME=temp, LANGUAGE="zh_CN", LC_ALL="C.UTF-8",
                          GDK_BACKEND="x11", XDG_SESSION_TYPE="x11")
        Atspi.init()
        verify(args.bin.resolve(), (args.peer_bin or args.bin).resolve(), Path(temp),
               (args.signaling_bin or args.bin).resolve())
