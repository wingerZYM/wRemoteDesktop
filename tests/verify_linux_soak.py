"""Alternate real Linux launchers or hold a call on a private virtual display."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from linux_endurance import TimedSession, confirm, report, require_virtual_display, resources
from session_endurance import add_options, configure_reminder, settings
from verify_linux_unified import (Atspi, click, client, control, descendants, get_code,
                                  home, post, request, running, status, wait)


def isolate():
    if not __debug__:
        raise RuntimeError("Test assertions must be enabled")
    if os.environ.pop("WRD_TEST_XVFB", "") != "private":
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "AT_SPI_BUS_ADDRESS"):
            os.environ.pop(key, None)
        os.environ["WRD_TEST_XVFB"] = "private"
        command = ["xvfb-run", "-a", "-s", "-screen 0 1280x720x24 -nolisten tcp",
                   "dbus-run-session", "--", sys.executable, "-Bu", *sys.argv]
        # D-Bus also writes to stdout. Forward only our structured records.
        with subprocess.Popen(command, stdout=subprocess.PIPE) as child:
            for line in child.stdout:
                if line.startswith(b'{"event":'):
                    sys.stdout.buffer.write(line)
                    sys.stdout.buffer.flush()
            raise SystemExit(child.wait())
    require_virtual_display()


def environment(directory):
    return dict(HOME=str(directory), XDG_CONFIG_HOME=str(directory), XDG_RUNTIME_DIR=str(directory),
                LANGUAGE="zh_CN", LC_ALL="C.UTF-8", GDK_BACKEND="x11", XDG_SESSION_TYPE="x11",
                GTK_IM_MODULE="simple")


def broker(signaling, directory, *, options=(), env=None, expected_version=None):
    return running([signaling / "wRDSignaling", "--listen-address=127.0.0.1",
                    "--advertise-host=127.0.0.1", "--port=0", "--allow-anonymous-hosts",
                    "--opens-per-minute=300", "--guest-opens-per-minute=300",
                    "--claim-misses-per-minute=300", f"--state-dir={directory}", *options], env=env,
                   stderr=subprocess.DEVNULL, expected_version=expected_version)


def exercise(args, directory):
    profile = directory / "signaling.conf"
    first = args.bin.resolve() / "wRemoteDesktop"
    second = (args.peer_bin or args.bin).resolve() / "wRemoteDesktop"
    flags = ["--wrd-adaptive-video=off"] if args.explicit_off else []
    report("start", **args.plan, rounds=args.rounds, hold=args.hold, explicit_off=args.explicit_off,
           binaries=[hashlib.sha256(p.read_bytes()).hexdigest() for p in (first, second)])
    with (broker(args.signaling_bin.resolve(), directory),
          client(first, profile, stderr=subprocess.DEVNULL, flags=flags) as a,
          client(second, profile, stderr=subprocess.DEVNULL, flags=flags) as b):
        for n in range(args.rounds):
            host, viewer, hbin, vbin = (a, b, first, second) if n % 2 == 0 else (b, a, second, first)
            start = time.monotonic()
            code, hpid = get_code(host, hbin)
            dialog, vpid = request(host, hpid, viewer, vbin, code)
            for pid, expected in ((hpid, flags), (vpid, [])):
                argv = Path(f"/proc/{pid}/cmdline").read_bytes().split(b"\0")
                assert [x.decode() for x in argv if x.startswith(b"--wrd-adaptive-video")] == expected
            confirm(dialog, hpid, hbin, "允许共享")
            wait(lambda: any(re.fullmatch(r"已显示远程桌面 [1-9]\d*x[1-9]\d*", x.get_name() or "")
                             for x in descendants(viewer)), "Missing first frame", 35)
            connected = time.monotonic()
            status(host, "本机正在共享")
            audio = control(host, Atspi.Role.CHECK_BOX, "共享此电脑的声音")
            assert audio and not audio.get_state_set().contains(Atspi.StateType.CHECKED)
            session = None
            if args.plan:
                session = TimedSession(args, n + 1, n % 2, hpid, vpid, hbin, connected,
                                       launchers=(host.get_process_id(), viewer.get_process_id()),
                                       check_status=lambda: status(host, "本机正在共享"))

                def exited():
                    return any(not Path(f"/proc/{pid}").exists() for pid in (hpid, vpid))

                session.hold(exited)
                if not args.expire:
                    status(host, "本机正在共享")
                    session.log("disconnect_requested")
            if not args.expire:
                click(viewer, "断开连接")
            home(viewer)
            home(host)
            assert not any(Path(f"/proc/{pid}").exists() for pid in (hpid, vpid))
            if session:
                session.log("reaped")
            assert post(profile, "/assist/claim", code)[0] == 404
            if session:
                session.log("home_old_code_invalid")
                fresh, child = get_code(host, hbin)
                assert fresh != code
                click(host, "停止协助")
                home(host)
                assert not Path(f"/proc/{child}").exists()
                assert post(profile, "/assist/claim", fresh)[0] == 404
                session.log("new_code_revoked")
            report("passed", round=n + 1, host_index=n % 2, connect_ms=round((connected-start)*1000),
                   launchers=[resources(x.get_process_id()) for x in (a, b)])
    report("complete", rounds=args.rounds)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, type=Path)
    parser.add_argument("--peer-bin", type=Path)
    parser.add_argument("--signaling-bin", required=True, type=Path)
    parser.add_argument("--rounds", type=int, default=2)
    parser.add_argument("--explicit-off", action="store_true", help="Check launcher override")
    add_options(parser)
    args = parser.parse_args()
    args.plan = settings(parser, args)
    if args.rounds < 1:
        parser.error("Use positive rounds")
    isolate()
    with TemporaryDirectory(prefix="wrd-soak-") as temp:
        os.environ.update(environment(temp))
        configure_reminder(temp, args.reminder_minutes)
        Atspi.init()
        try:
            exercise(args, Path(temp))
        except Exception as exc:
            report("failed", error=type(exc).__name__)
            raise


if __name__ == "__main__":
    main()
