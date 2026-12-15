"""From Windows, test an SSH-launched Mac Host against a real Windows Viewer."""
import argparse
from contextlib import ExitStack
from getpass import getpass
from pathlib import Path
import queue
import re
import subprocess
import tempfile
import threading

from mac_app_fixture import staged_mac_app
from signaling_fixture import bad_profile, broker, post


def stop(process):
    if process.stdin and not process.stdin.closed:
        process.stdin.close()
    try:
        process.wait(timeout=12)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=8)


def wait_ready(host, records):
    while True:
        line = records.get(timeout=30)
        if line is None:
            raise RuntimeError(f"Mac Host exited before registration ({host.wait(timeout=5)})")
        if re.fullmatch(r"READY [0-9]{12}", line):
            return line[6:]
        if line in ("HOST_ERROR", "CONFIG_ERROR", "UNREACHABLE", "PIN_MISMATCH"):
            raise RuntimeError("Mac Host reported " + line)


def windows_first_frame(viewer, profile, code):
    command = [viewer, "--role=viewer", "--desktop-session", "--first-frame", "--signaling-config=" + str(profile)]
    peer = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL)
    try:
        peer.stdin.write((code + "\n").encode("ascii"))
        peer.stdin.flush()
        status = peer.wait(timeout=110)
        return status, peer.stdout.read().decode("ascii").splitlines()
    finally:
        stop(peer)


def check_video_limits(host, viewer):
    for role, lines in (("Host", host), ("Viewer", viewer)):
        peer = [s for s in lines if s.startswith("VIDEO_LIMIT ")]
        if not peer or not all("ok=1" in s for s in peer):
            raise RuntimeError(f"{role} connection bitrate limit missing or failed: {peer}")
    senders = [s for s in host if s.startswith("VIDEO_SENDER_LIMIT ")]
    if not senders or not all("ok=1" in s for s in senders):
        raise RuntimeError(f"Host video Sender limit missing or failed: {senders}")
    if any(s.startswith("VIDEO_SENDER_LIMIT ") for s in viewer):
        raise RuntimeError("Receive-only Viewer tried to set video Sender limits")


def require_frame(result, reply):
    frames = [s for s in reply if re.fullmatch(r"FIRST_FRAME [1-9]\d*x[1-9]\d*", s)]
    if result or "REQUESTING" not in reply or "CONNECTED" not in reply or len(frames) != 1:
        raise RuntimeError(f"Windows Viewer did not decode the Mac desktop: {reply}")
    print("PASS Windows Viewer decoded the Mac desktop:", frames[0])


def verify(args):
    with staged_mac_app(args) as (cmd, binary), tempfile.TemporaryDirectory() as state, broker(
            args.signaling_bin, Path(state), options=("--listen-address=" + args.address,
                                                     "--advertise-host=" + args.address)) as profile:
        perms = subprocess.check_output(cmd(binary + " --check-permissions"), timeout=15).decode().strip()
        if not re.fullmatch(r"desktop=[01] screen_recording=[01] accessibility=[01]", perms):
            raise RuntimeError("Unexpected permission probe result")
        print("Mac", perms, flush=True)
        for file, expected in [(None, "CONFIG_ERROR"), (bad_profile(profile), "PIN_MISMATCH")]:
            if file:
                subprocess.run(cmd("cat > signaling.conf"), input=file.read_bytes(), check=True, timeout=15)
            options = " --desktop-session --role=host" if file else " --desktop-session --role=host --signaling-config=missing.conf"
            result = subprocess.run(cmd(binary + options), stdin=subprocess.DEVNULL,
                                    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=30)
            if not result.returncode or result.stdout.decode().splitlines() != [expected]:
                raise RuntimeError(f"Expected {expected}, exit {result.returncode}, {result.stdout!r}")
            print("PASS", expected, flush=True)
        subprocess.run(cmd("cat > signaling.conf"), input=profile.read_bytes(), check=True, timeout=15)
        with ExitStack() as stack:
            host = subprocess.Popen(cmd("exec " + binary + " --desktop-session --role=host"),
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            stack.callback(stop, host)
            events = queue.Queue()
            statuses = []

            def read():
                for data in host.stdout:
                    line = data.decode("ascii").strip()
                    events.put(line)
                    if not line.startswith("READY "):
                        statuses.append(line)
                    if line == "CONSENT_REQUIRED":
                        print("Mac native consent is open; the local Mac user must choose Share.", flush=True)
                events.put(None)

            reader = threading.Thread(target=read, daemon=True)
            reader.start()
            code = wait_ready(host, events)
            print("PASS Mac Host registered and published its support code", flush=True)
            result, reply = windows_first_frame(args.viewer, profile, code)
            stop(host)
            reader.join(timeout=5)
            if "REQUESTING" not in reply or "CONNECTING" not in statuses:
                raise RuntimeError(f"Did not reach Mac session authentication: {statuses}, {reply}")
            if args.expect_frame:
                if "CONSENT_REQUIRED" not in statuses or "CONNECTED" not in statuses:
                    raise RuntimeError(f"Mac consent or connection missing: {statuses}")
                require_frame(result, reply)
                check_video_limits(statuses, reply)
            else:
                denied = set(statuses).intersection({"NO_DESKTOP", "PERMISSIONS_REQUIRED", "CONSENT_REQUIRED"})
                if not denied or not result or "CONNECTED" in statuses + reply or any(
                        s.startswith("FIRST_FRAME ") for s in reply):
                    raise RuntimeError(f"Expected a blocked session: {statuses}, {reply}")
                expected = denied.intersection({"NO_DESKTOP", "PERMISSIONS_REQUIRED"})
                if not expected.issubset(reply):
                    raise RuntimeError(f"Viewer lost the Host failure: {expected}, {reply}")
                print("PASS Windows Viewer requested the Mac desktop; no CONNECTED or FIRST_FRAME:",
                      ", ".join(sorted(denied)))
            if host.returncode or "REVOKED" not in statuses or post(profile, "/assist/claim", code)[0] != 404:
                raise RuntimeError(f"Host failed to revoke its code on exit: {host.returncode}, {statuses}")
            print("PASS Mac Host exited cleanly and its code was revoked")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--viewer", required=True, type=Path)
    p.add_argument("--signaling-bin", type=Path)
    p.add_argument("--package", type=Path)
    p.add_argument("--address", help="Windows address reachable from the Mac")
    p.add_argument("--mac", help="Mac SSH hostname or alias")
    p.add_argument("--wsl-distro")
    p.add_argument("--expect-frame", action="store_true",
                   help="require a decoded frame after physical confirmation on an authorized Mac desktop")
    p.add_argument("--desktop-profile", type=Path,
                   help="use an existing signaling.conf and a code from a Mac Host opened in Finder")
    args = p.parse_args()
    if args.desktop_profile:
        code = getpass("Enter the 12-digit code shown on the Mac desktop: ").strip()
        if not re.fullmatch(r"[0-9]{12}", code):
            p.error("Expected a 12-digit code")
        print("Please choose Share on the Mac when the Windows request appears.", flush=True)
        require_frame(*windows_first_frame(args.viewer, args.desktop_profile.resolve(strict=True), code))
    else:
        if not (args.signaling_bin and args.package and args.address and args.mac):
            p.error("SSH verification requires --signaling-bin, --package, --address and --mac")
        verify(args)
