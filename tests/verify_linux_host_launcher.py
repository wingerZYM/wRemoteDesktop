"""Exercise the release GTK Host with a real loopback broker on an isolated desktop."""
import argparse
import os
from contextlib import contextmanager
from pathlib import Path
import re
import shutil
import signal
import subprocess
import time
from tempfile import TemporaryDirectory

from signaling_fixture import post
from verify_linux_shell import Atspi, descendants, wait, window
from verify_linux_signaling import running


@contextmanager
def launcher(binary, profile, role):
    process = subprocess.Popen([binary, f"--role={role}", f"--signaling-config={profile}"])
    try:
        root = wait(lambda: window(process, "wRemoteDesktop"), f"Missing {role} window")
        yield root
    finally:
        process.terminate()
        process.wait(timeout=10)


def control(root, role, name=None):
    return next((node for node in descendants(root) if node.get_role() == role and
                 node.get_state_set().contains(Atspi.StateType.SHOWING) and
                 (name is None or node.get_name() == name)), None)


def click(root, label):
    def enabled():
        button = control(root, Atspi.Role.PUSH_BUTTON, label)
        return button if button and button.get_state_set().contains(Atspi.StateType.SENSITIVE) else None

    assert wait(enabled, f"{label} unavailable").do_action(0)


def status(root, text):
    wait(lambda: control(root, Atspi.Role.LABEL, text), f"Missing status: {text}")


def check_timeout(host, binary, entry):
    # Freeze only this launcher's session child. The pidfd stays tied to the
    # same process until the test observes the grace timer firing.
    pid = host.get_process_id()
    child, = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
    fd = os.pidfd_open(int(child))
    try:
        proc = Path(f"/proc/{child}")
        assert (proc / "exe").samefile(binary)
        assert {b"--desktop-session", b"--role=host"} <= set((proc / "cmdline").read_bytes().split(b"\0"))
        signal.pidfd_send_signal(fd, signal.SIGSTOP)
        begin = time.monotonic()
        click(host, "停止协助")
        status(host, "正在停止协助…")
        button = control(host, Atspi.Role.PUSH_BUTTON, "停止协助")
        assert not button.get_state_set().contains(Atspi.StateType.SENSITIVE)
        assert Atspi.Text.get_text(entry, 0, -1) == ""
        status(host, "本次协助已结束。")
        elapsed = time.monotonic() - begin
        assert 7 <= elapsed < 12 and Atspi.Text.get_text(entry, 0, -1) == ""
        print(f"PASS unresponsive child stopped after {elapsed:.1f}s", flush=True)
    finally:
        try:
            signal.pidfd_send_signal(fd, signal.SIGCONT)
        except ProcessLookupError:
            pass
        os.close(fd)


def verify(binaries, signaling, directory, timeout, expiry):
    profile = directory / "signaling.conf"
    host_config = directory / "host.conf"
    command = [signaling, "--listen-address=127.0.0.1", "--advertise-host=127.0.0.1",
               "--port=0", "--allow-anonymous-hosts", f"--state-dir={directory}"]
    with running(command):
        shutil.copyfile(profile, host_config)
        with launcher(binaries / "wRemoteDesktop", host_config, "host") as host:
            entry = control(host, Atspi.Role.TEXT)
            used = set()

            def text():
                return Atspi.Text.get_text(entry, 0, -1)

            def ready():
                status(host, "等待连接 · 协助码 5 分钟内有效，仅可使用一次")
                assert re.fullmatch(r"[0-9]{4}( [0-9]{4}){2}", text())
                code = text().replace(" ", "")
                assert re.fullmatch(r"[0-9]{12}", code) and code not in used
                used.add(code)
                return code

            def ended(code):
                status(host, "本次协助已结束。")
                assert text() == "" and control(host, Atspi.Role.PUSH_BUTTON, "生成新协助码")
                assert post(profile, "/assist/claim", code)[0] == 404

            first = ready()  # The first session starts when the Host window opens.
            click(host, "停止协助")
            ended(first)
            print("PASS automatic code, stop, old lease revoked", flush=True)

            click(host, "生成新协助码")
            second = ready()
            with launcher(binaries / "wRemoteDesktop", profile, "viewer") as viewer:
                # A code copied as displayed, including its spaces, must reach
                # the same signaling lease as the plain clipboard value.
                assert control(viewer, Atspi.Role.TEXT).set_text_contents(text())
                click(viewer, "连接")
                status(viewer, "等待对方确认共享。")
                status(host, "收到协助请求，等待本机确认。")
                assert text() == ""
                click(viewer, "取消连接")
                status(viewer, "本次连接请求已取消。")
                ended(second)
            print("PASS peer withdrawal, Host returned to manual renewal", flush=True)

            host_config.unlink()
            click(host, "生成新协助码")
            status(host, "信令配置无效，请检查启动参数或 signaling.conf。")
            wait(lambda: control(host, Atspi.Role.PUSH_BUTTON, "生成新协助码"), "Host did not exit")
            assert text() == ""
            shutil.copyfile(profile, host_config)
            click(host, "生成新协助码")
            third = ready()
            if expiry:
                begin = time.monotonic()
                wait(lambda: control(host, Atspi.Role.LABEL, "协助码已过期，请重新生成。"),
                     "Unclaimed code did not expire", 315)
                assert time.monotonic() - begin >= 298 and text() == ""
                click(host, "生成新协助码")
                assert post(profile, "/assist/claim", third)[0] == 404
                third = ready()
                print("PASS expired code cleared; manual renewal in original window", flush=True)
            if timeout:
                check_timeout(host, binaries / "wRemoteDesktop", entry)
                click(host, "生成新协助码")
                third = ready()
            click(host, "停止协助")
            ended(third)
            print("PASS configuration failure, new code in original Host window", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--signaling", type=Path, required=True)
    parser.add_argument("--check-timeout", action="store_true",
                        help="also suspend the test child to verify the eight-second stop timer")
    parser.add_argument("--check-expiry", action="store_true")
    args = parser.parse_args()
    Atspi.init()
    with TemporaryDirectory() as temp:
        os.environ.update(XDG_CONFIG_HOME=temp, LANGUAGE="zh_CN", LC_ALL="C.UTF-8")
        verify(args.bin.resolve(), args.signaling.resolve(), Path(temp), args.check_timeout, args.check_expiry)
