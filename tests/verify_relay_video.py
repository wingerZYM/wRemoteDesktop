"""Test fixed and experimental policies through a disposable local TURN/TCP relay."""
import argparse
from contextlib import ExitStack
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import secrets
import socket
import statistics
import subprocess
import tempfile
import time

import replay_video
from verify_linux_calls import Channel, motion, stop
from verify_linux_host_launcher import click
from verify_linux_shell import Atspi, wait, window_for_pid
from verify_linux_soak import broker, environment, isolate, report
from verify_mac_host import check_video_limits


def relay(stack, args, state):
    ip = args.relay_ip
    with socket.socket() as sock:
        sock.bind((str(ip), 0))  # Require an address on this test host.
        port = sock.getsockname()[1]
    secret = secrets.token_urlsafe(36)
    config = state / "turn.conf"
    config.write_text(f"""listening-ip={ip}
listening-port={port}
relay-ip={ip}
realm=wrd-test.invalid
use-auth-secret
static-auth-secret={secret}
no-tls
no-dtls
no-cli
no-tcp-relay
no-multicast-peers
denied-peer-ip=0.0.0.0-255.255.255.255
allowed-peer-ip={ip}
total-quota=4
user-quota=4
max-bps={args.relay_kbps * 125}
relay-threads=1
no-stdout-log
simple-log
log-file={state}/relay.log
pidfile={state}/relay.pid
userdb={state}/relay.sqlite
""")
    env = os.environ.copy()
    if args.turn_lib:
        env["LD_LIBRARY_PATH"] = str(args.turn_lib.resolve())
    turn = subprocess.Popen([args.turnserver.resolve(), "-c", config], env=env, cwd=state,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    stack.callback(stop, turn)
    time.sleep(.4)
    if turn.poll() is not None:
        raise RuntimeError("TURN startup failed")
    stack.enter_context(broker(args.signaling_bin.resolve(), state,
                               options=("--relay-only", f"--turn-urls=turn:{ip}:{port}?transport=tcp",
                                        f"--turn-max-rate-kbps={args.limit_kbps}"),
                               env=dict(os.environ, TURN_SECRET=secret)))
    return turn


def exercise(Gtk, args, state, mode, tag):
    with ExitStack() as stack:
        turn = relay(stack, args, state)
        flags = [] if mode == "default" else [f"--wrd-adaptive-video={mode}"]
        profile = f"--signaling-config={state / 'signaling.conf'}"
        host = Channel(stack, [args.host, "--desktop-session", "--role=host", profile, *flags],
                       os.environ.copy(), capture=True)
        ready = host.expect("READY ")
        assert re.fullmatch(r"READY [0-9]{12}", ready)
        other = state / "peer"
        other.mkdir(mode=0o700)
        env = dict(os.environ, **environment(other))
        env.pop("AT_SPI_BUS_ADDRESS", None)
        viewer = Channel(stack, ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24 -nolisten tcp",
                                 "dbus-run-session", "--", args.viewer, "--desktop-session",
                                 "--role=viewer", profile], env, capture=True)
        stack.callback(stop, host.process)
        viewer.send(ready[6:])
        click(wait(lambda: window_for_pid(host.process.pid, "远程协助 · 共享请求"),
                   "No local confirmation"), "允许共享")
        viewer.expect("FIRST_FRAME ")
        assert host.peer.wait(6) and viewer.peer.wait(6)
        if args.interrupt:
            start = time.monotonic()
            stop(turn)
            wait(lambda: host.process.poll() is not None, "Host did not exit after TURN loss", 90)
            wait(lambda: viewer.process.poll() is not None, "Viewer did not exit after TURN loss", 30)
            report("disconnected", tag=tag, elapsed_ms=round((time.monotonic()-start)*1000))
        else:
            start = motion(Gtk, host, viewer, args.duration)
        for endpoint in (host, viewer):
            routes = [line for line in endpoint.status if line.startswith("ICE_SELECTED ")]
            assert routes and all("local=relay remote=relay transport=tcp" in x for x in routes)
        check_video_limits(host.status, viewer.status)
        if args.interrupt:
            return
        rows = list(replay_video.parse(list(host.trace)))
        if args.output:
            with (args.output / (tag + ".jsonl")).open("x") as log:
                for row in rows:
                    print(json.dumps(dict(row, schema=1)), file=log)
        assert len(rows) >= 2 and host.frames > 0 and viewer.paint_samples > 0
        limits = [x for x in host.status if x.startswith("VIDEO_LIMIT relay=1 transport=tcp ")]
        assert limits
        assert sum("start=0 " not in x for x in limits) <= 1
        for line in limits:
            assert int(re.search(r"max=(\d+)", line)[1]) <= args.limit_kbps * 1000
        for row in rows:
            if mode in ("default", "off"):
                replay_video.validate_limit(row, min(args.limit_kbps*1000, 5500000))
            replay_video.validate_mode(row, "off" if mode == "default" else mode)
        if args.controller and mode in ("observe", "on"):
            for row in replay_video.decisions(list(replay_video.replay(rows)), args.controller, 12000000):
                replay_video.check_decision(row)
        # Ignore the first two seconds after motion resumes and the idle intervals.
        moving = [fps for t, fps in viewer.paint if 2 <= (t-start) % 30 < 20
                  and 0 < t-start <= args.duration]
        assert moving, "Missing Viewer paint measurements"
        if mode in ("observe", "on") and "adaptive_mode" in rows[0]:
            assert all(row.get("initial_bps") and row.get("adaptive_mode") == mode for row in rows)
        report("passed", tag=tag, mode=mode, route="tcp", samples=len(rows),
               median_motion_fps=statistics.median(moving),
               frames=host.frames, paint_samples=viewer.paint_samples,
               backend=rows[-1].get("encoder_backend"), codec=rows[-1].get("encoder_codec"),
               first_limit=rows[0]["limit_bps"], epoch=rows[-1]["route_epoch"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("bin", "peer-bin", "signaling-bin", "turnserver"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--turn-lib", type=Path)
    parser.add_argument("--relay-ip", type=ipaddress.IPv4Address, required=True)
    parser.add_argument("--limit-kbps", type=int, default=12000, help="Signaling ceiling")
    parser.add_argument("--relay-kbps", type=int, default=7200, help="coturn per-session budget")
    parser.add_argument("--controller", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument("--duration", type=int, default=10)
    parser.add_argument("--interrupt", action="store_true", help="Stop disposable relay during calls")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--abba", action="store_true", help="Interleave default, on, on, default")
    group.add_argument("--modes", nargs="+", choices=("default", "off", "observe", "on"),
                        default=["default"])
    args = parser.parse_args()
    if (not any(args.relay_ip in ipaddress.ip_network(net)
                for net in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"))
            or args.duration < 3 or args.rounds < 1 or not 300 <= args.limit_kbps <= 100000
            or not 300 <= args.relay_kbps <= 100000):
        parser.error("Use a local private IPv4 address, valid limit, positive rounds and duration >= 3")
    if args.abba:
        args.modes = ["default", "on", "on", "default"]
    if args.interrupt and args.modes != ["default"]:
        parser.error("Use default policy for interruption tests")
    isolate()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
    args.host = args.bin.resolve() / "wRemoteDesktop"
    args.viewer = args.peer_bin.resolve() / "wRemoteDesktop"
    report("start", rounds=args.rounds, binaries=[hashlib.sha256(x.read_bytes()).hexdigest()
                              for x in (args.host, args.viewer)], modes=args.modes,
           limit_kbps=args.limit_kbps, relay_kbps=args.relay_kbps,
           interrupt=args.interrupt, duration=args.duration)
    with tempfile.TemporaryDirectory(prefix="wrd-relay-") as tmp:
        os.environ.update(environment(tmp))
        import gi
        gi.require_version("Gtk", "3.0")
        from gi.repository import Gtk
        Gtk.init([])
        Atspi.init()
        for n in range(args.rounds):
            for i, mode in enumerate(args.modes):
                tag = f"{n+1:03}-{i+1:02}-{mode}"
                with tempfile.TemporaryDirectory(dir=tmp) as state:
                    try:
                        exercise(Gtk, args, Path(state), mode, tag)
                    except Exception as exc:
                        report("failed", tag=tag, error=type(exc).__name__)
                        raise
    report("complete")


if __name__ == "__main__":
    main()
