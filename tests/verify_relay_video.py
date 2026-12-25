"""Test fixed and experimental policies through a disposable local TURN relay."""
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

import relay_tls
import replay_video
from linux_endurance import confirm
from session_report import relay_limit
from verify_linux_calls import Channel, configure_viewer, motion, stop
from verify_linux_shell import Atspi, wait, window_for_pid
from verify_linux_soak import broker, environment, isolate, report
from verify_mac_host import check_video_limits


def relay(stack, args, state):
    ip = args.relay_ip
    with socket.socket() as sock:
        sock.bind((str(ip), 0))  # Require an address on this test host.
        port = sock.getsockname()[1]
    tls = args.transport == "tls"
    security = relay_tls.configure(state, ip) if tls else "no-tls"
    secret = secrets.token_urlsafe(36)
    config = state / "turn.conf"
    config.write_text(f"""listening-ip={ip}
listening-port={port}
relay-ip={ip}
realm=wrd-test.invalid
use-auth-secret
static-auth-secret={secret}
{security}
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
    url = f"turns:{ip}:443?transport=tcp" if tls else f"turn:{ip}:{port}?transport={args.transport}"
    options = ["--relay-only", f"--turn-urls={url}"]
    if not args.legacy_signaling_version:
        options.append(f"--turn-max-rate-kbps={args.limit_kbps}")
    stack.enter_context(broker(args.signaling_bin.resolve(), state, options=options,
                               expected_version=args.legacy_signaling_version,
                               env=dict(os.environ, TURN_SECRET=secret)))
    return turn


def check_repeat_trial(trace, rows, arm, mode, limit):
    # Read the two test-only fields from the same snapshot used for replay.
    # A regular client lacks both and cannot pass as an inactive trial.
    samples = [json.loads(line.removeprefix(b"VIDEO_SAMPLE ")) for line in trace
               if line.startswith(b"VIDEO_SAMPLE ")]
    assert len(samples) == len(rows) >= 2
    eligible = arm == "B" and mode == "default" and 0 < limit <= 2000000
    active = extensions = 0
    for sample, row in zip(samples, rows):
        assert row.get("encoder_codec") == "AV1" and row.get("encoder_backend") == "libaom"
        assert row.get("streams") == row.get("sender_count") == 1
        assert int(sample["elapsed_ms"]) == row["elapsed_ms"]
        enabled = eligible and 500 <= row.get("sample_ms", 0) <= 1500
        assert sample["trial_active"] == int(enabled)
        count = sample["trial_extensions"]
        assert type(count) is int and count >= extensions
        assert active or count == 0
        active += int(enabled)
        extensions = count
    assert bool(active) == eligible and bool(extensions) == eligible
    return dict(trial_active_samples=active, trial_extensions=extensions)


def exercise(Gtk, args, state, mode, tag):
    with ExitStack() as stack:
        turn = relay(stack, args, state)
        policy = "on" if mode == "on-feedback" else mode
        flags = [] if policy == "default" else [f"--wrd-adaptive-video={policy}"]
        if mode == "on-feedback":
            flags.append("--wrd-video-feedback")
        if args.av1_repeat_trial == "B":
            flags.append("--wrd-test-av1-repeat")
        profile = f"--signaling-config={state / 'signaling.conf'}"
        tls = args.transport == "tls"
        launcher = [state.parent / "client", state / "ca.pem"] if tls else []
        host_env = dict(os.environ, **environment(state)) if tls else os.environ.copy()
        host = Channel(stack, [*launcher, args.host, "--desktop-session", "--role=host", profile,
                               *flags], host_env, capture=True)
        ready = host.expect("READY ")
        assert re.fullmatch(r"READY [0-9]{12}", ready)
        other = state / "peer"
        other.mkdir(mode=0o700)
        configure_viewer(other, args)
        settings = other / "wRD" / "settings.json"
        saved = settings.read_bytes() if settings.exists() else None
        switches = []
        if args.override_receive_mbps:
            switches.append(f"--wrd-video-receive-bps={args.override_receive_mbps * 1000000}")
        if args.h264_only:
            switches.append("--viewer-video-codec=h264")
        env = dict(os.environ, **environment(other))
        env.pop("AT_SPI_BUS_ADDRESS", None)
        viewer = Channel(stack, ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24 -nolisten tcp",
                                 "dbus-run-session", "--", *launcher, args.viewer, "--desktop-session",
                                 "--role=viewer", profile, *switches], env, capture=True)
        stack.callback(stop, host.process)
        viewer.send(ready[6:])
        dialog = wait(lambda: window_for_pid(host.process.pid, "远程协助 · 共享请求"),
                      "No local confirmation")
        confirm(dialog, host.process.pid, args.host, "允许共享")
        viewer.expect("FIRST_FRAME ")
        assert host.peer.wait(6) and viewer.peer.wait(6)
        if args.interrupt:
            start = time.monotonic()
            stop(turn)
            wait(lambda: host.process.poll() is not None, "Host did not exit after TURN loss", 90)
            wait(lambda: viewer.process.poll() is not None, "Viewer did not exit after TURN loss", 30)
            elapsed_ms = round((time.monotonic()-start)*1000)
        else:
            start = motion(Gtk, host, viewer, args.duration)
        ice = {}
        for role, endpoint in (("host", host), ("viewer", viewer)):
            routes = [line for line in endpoint.status if line.startswith("ICE_SELECTED ")]
            assert routes, f"Missing {role} ICE selection"
            for line in routes:
                values = dict(field.split("=", 1) for field in line.split()[1:])
                selected = [values[key] for key in ("local", "remote", "transport")]
                assert selected == ["relay", "relay", args.transport], (role, selected)
                ice[role] = selected
        check_video_limits(host.status, viewer.status)
        if saved is not None:
            assert settings.read_bytes() == saved, "Connection changed saved Viewer preferences"
        if args.interrupt:
            report("disconnected", tag=tag, elapsed_ms=elapsed_ms, route=args.transport, ice=ice)
            return
        trace = list(host.trace)
        rows = list(replay_video.parse(trace))
        if args.output:
            with (args.output / (tag + ".jsonl")).open("x") as log:
                for row in rows:
                    print(json.dumps(dict(row, schema=1)), file=log)
        assert len(rows) >= 2 and host.frames > 0 and viewer.paint_samples > 0
        prefix = f"VIDEO_LIMIT relay=1 transport={args.transport} "
        limits = [x for x in host.status if x.startswith(prefix)]
        assert limits
        assert sum("start=0 " not in x for x in limits) <= 1
        for line in limits:
            assert int(re.search(r"max=(\d+)", line)[1]) <= args.limit_kbps * 1000
        for row in rows:
            assert row.get("route") == "relay" and row.get("transport") == args.transport
            if mode in ("default", "off") or args.override_receive_mbps or args.h264_only:
                replay_video.validate_limit(row, args.expected_limit)
            replay_video.validate_mode(row, "off" if policy == "default" else policy)
        if args.controller and policy in ("observe", "on"):
            for row in replay_video.decisions(list(replay_video.replay(rows)), args.controller, 12000000):
                replay_video.check_decision(row)
        # Ignore the first two seconds after motion resumes and the idle intervals.
        moving = [fps for t, fps in viewer.paint if 2 <= (t-start) % 30 < 20
                  and 0 < t-start <= args.duration]
        assert moving, "Missing Viewer paint measurements"
        evidence = {}
        if tls:
            ports = relay_tls.client_ports(state, args.relay_ip, host.process.pid)
            paints = sum(fps > 0 for fps in moving)
            assert paints >= 2 and statistics.median(moving) > 0, "Missing sustained Viewer painting"
            evidence.update(client_ports=ports, udp_blocked=True, first_frame=True,
                            moving_paints=paints)
        if policy in ("observe", "on") and "adaptive_mode" in rows[0]:
            assert all(row.get("initial_bps") and row.get("adaptive_mode") == policy for row in rows)
        # A requested feedback extension does not imply support on either peer.
        feedback = {r["feedback_sequence"] for r in rows if r.get("feedback_sequence")}
        capture_samples = sum(r.get("capture_moving") == 1 for r in rows)
        if mode == "on":
            assert not feedback and not capture_samples
        codec = rows[-1].get("encoder_codec")
        if args.h264_only:
            assert codec == "H264"
        elif args.prefer_codec == "vp9":
            assert codec == "VP9"
        if codec == "VP9" and (args.prefer_codec == "vp9" or args.expect_software):
            backend = rows[-1].get("encoder_backend")
            assert backend in ("hardware", "libvpx")
            if backend == "hardware":
                assert rows[-1].get("encoder_path") in ("vea", "native")
            if args.expect_software:
                assert backend == "libvpx"
            decoded = [line.split("backend=", 1)[1].split()[0] for line in viewer.status
                       if line.startswith("VIDEO_DECODER codec=VP9 backend=")]
            assert decoded and decoded[-1] in ("libvpx", "VA-API", "D3D11", "VideoToolbox-hardware")
            evidence.update(vp9_decoded=True, vp9_decoder=decoded[-1])
        fallback = {}
        for field, prefix in (("vea", "VIDEO_VEA_FALLBACK"), ("encoder", "VIDEO_ENCODER_FALLBACK")):
            for line in host.status:
                match = re.fullmatch(rf"{prefix} codec={codec} reason=([a-z-]+)", line)
                if match:
                    fallback[field] = match[1]
        path = rows[-1].get("encoder_path")
        backend = rows[-1].get("encoder_backend")
        if args.expect_software and codec != "VP9":
            assert "encoder" in fallback and backend == {"AV1": "libaom", "H264": "OpenH264"}[codec]
        if args.expect_hardware:
            assert backend == "hardware" and path == args.expect_hardware
        if args.expect_software or args.expect_hardware:
            assert any(row.get("encoder_backend") == backend and row.get("encoder_codec") == codec
                       and row.get("encoder_path") == path and row.get("encoded_frames", 0)
                       for row in rows), "Missing output frames on the expected encoder"
        trial = {}
        if args.av1_repeat_trial:
            trial = check_repeat_trial(trace, rows, args.av1_repeat_trial, mode, args.expected_limit)
        report("passed", tag=tag, mode=mode, route=args.transport, ice=ice, samples=len(rows),
               feedback_sequences=len(feedback), capture_samples=capture_samples,
               cuts=sum(r.get("adapt_reason") in ("congested", "severe") for r in rows),
               raises=sum(r.get("adapt_reason") == "raise" for r in rows),
               fallback=fallback, codec=codec, backend=backend, encoder_path=path,
               median_motion_fps=statistics.median(moving),
               frames=host.frames, paint_samples=viewer.paint_samples,
               first_limit=rows[0]["limit_bps"], epoch=rows[-1]["route_epoch"], **trial, **evidence)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("bin", "peer-bin", "signaling-bin", "turnserver"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--turn-lib", type=Path)
    parser.add_argument("--transport", choices=("tcp", "udp", "tls"), default="tcp")
    parser.add_argument("--prefer-codec", choices=("av1", "h264", "vp9"))
    parser.add_argument("--receive-mbps", type=int, choices=(2, 5, 10, 20))
    parser.add_argument("--override-receive-mbps", type=int, choices=(2, 5, 10, 20),
                        help="Override the saved receive limit for this session only")
    parser.add_argument("--expect-ignored-limit", action="store_true",
                        help="Check 2.3.8 Viewer without negotiated route extensions")
    parser.add_argument("--h264-only", action="store_true",
                        help="Require H.264 via the explicit Viewer switch")
    encoder = parser.add_mutually_exclusive_group()
    encoder.add_argument("--expect-software", action="store_true",
                         help="Require software frames and a fallback reason for hardware-capable codecs")
    encoder.add_argument("--expect-hardware", choices=("vea", "native"),
                         help="Require frames from this hardware encoder path")
    parser.add_argument("--relay-ip", type=ipaddress.IPv4Address, required=True)
    signaling = parser.add_mutually_exclusive_group()
    signaling.add_argument("--limit-kbps", type=int, default=12000, help="Signaling ceiling")
    signaling.add_argument("--legacy-signaling-version",
                           help="Check this old broker's version and omit the TURN ceiling option")
    parser.add_argument("--relay-kbps", type=int, default=7200, help="coturn per-session budget")
    parser.add_argument("--av1-repeat-trial", choices=("A", "B"),
                        help="Check the isolated Linux 159 software AV1 client, A original or B trial")
    parser.add_argument("--controller", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--rounds", type=int, default=1)
    parser.add_argument("--duration", type=int, default=10)
    parser.add_argument("--interrupt", action="store_true", help="Stop disposable relay during calls")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--abba", action="store_true", help="Interleave default, on, on, default")
    group.add_argument("--modes", nargs="+", choices=("default", "off", "observe", "on", "on-feedback"),
                        default=["default"])
    args = parser.parse_args()
    if (not any(args.relay_ip in ipaddress.ip_network(net)
                for net in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"))
            or args.duration < 3 or args.rounds < 1 or not 300 <= args.limit_kbps <= 100000
            or not 300 <= args.relay_kbps <= 100000):
        parser.error("Use a local private IPv4 address, valid limit, positive rounds and duration >= 3")
    if args.abba:
        args.modes = ["default", "on", "on", "default"]
    if args.av1_repeat_trial and (
            args.interrupt or args.transport != "tcp" or args.h264_only or args.expect_hardware
            or args.prefer_codec in ("h264", "vp9") or args.bin.resolve() != args.peer_bin.resolve()
            or any(mode not in ("default", "off") for mode in args.modes)):
        parser.error("Use one isolated AV1 trial build with fixed policy and TURN/TCP")
    if args.interrupt and (args.modes != ["default"] or args.expect_software or args.expect_hardware):
        parser.error("Interruption tests use default policy and do not measure encoder output")
    if args.transport == "udp" and any(mode not in ("default", "off") for mode in args.modes):
        parser.error("The adaptive controller requires a stream-oriented relay")
    comparison = args.override_receive_mbps or args.expect_ignored_limit
    if comparison or args.h264_only:
        if args.interrupt or any(m in ("on", "on-feedback") for m in args.modes):
            parser.error("Test Viewer overrides with a fixed budget and an active relay")
    if args.expect_ignored_limit and "observe" in args.modes:
        parser.error("Observation negotiates the route extension")
    try:
        args.expected_limit = relay_limit(args.transport, args.limit_kbps, args.receive_mbps,
                                          args.override_receive_mbps, args.expect_ignored_limit)
    except ValueError as exc:
        parser.error(str(exc))
    if args.transport == "tls":
        if (args.interrupt or args.duration < 5
                or any(mode not in ("default", "off") for mode in args.modes)):
            parser.error("Isolated TLS requires default/off, active relay and duration >= 5")
        relay_tls.isolate(args.relay_ip)
    isolate()
    if args.output:
        args.output.mkdir(parents=True, exist_ok=False)
    args.host = args.bin.resolve() / "wRemoteDesktop"
    args.viewer = args.peer_bin.resolve() / "wRemoteDesktop"
    versions = {}
    for role, binary in (("host", args.host), ("viewer", args.viewer)):
        output = subprocess.check_output([binary, "--version"], text=True, timeout=5).strip()
        assert re.fullmatch(r"wRemoteDesktop \d+\.\d+\.\d+", output)
        versions[role] = output.split()[-1]
    if args.expect_ignored_limit and versions["viewer"] != "2.3.8":
        parser.error("--expect-ignored-limit requires a 2.3.8 Viewer")
    report("start", versions=versions, rounds=args.rounds, binaries=[hashlib.sha256(x.read_bytes()).hexdigest()
                              for x in (args.host, args.viewer)], modes=args.modes,
           limit_kbps=args.limit_kbps, relay_kbps=args.relay_kbps,
           interrupt=args.interrupt, duration=args.duration, transport=args.transport,
           prefer_codec=args.prefer_codec, receive_mbps=args.receive_mbps,
           override_receive_mbps=args.override_receive_mbps, h264_only=args.h264_only,
           expect_ignored_limit=args.expect_ignored_limit,
           legacy_signaling_version=args.legacy_signaling_version,
           expect_software=args.expect_software, expect_hardware=args.expect_hardware,
           **({"tls_port": 443} if args.transport == "tls" else {}),
           **({"av1_repeat_trial": args.av1_repeat_trial} if args.av1_repeat_trial else {}))
    with tempfile.TemporaryDirectory(prefix="wrd-relay-") as tmp:
        os.environ.update(environment(tmp))
        if args.transport == "tls":
            relay_tls.build_launcher(Path(tmp))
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
