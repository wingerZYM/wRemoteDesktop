"""Linux attended relay test against a configured coturn and an isolated 157 broker."""
import argparse
from contextlib import ExitStack
import ctypes
import errno
import os
from pathlib import Path
import queue
import re
import signal
import socket
import subprocess
import sys
import threading
import time

from verify_host_admission import issue, service


def exec_without_udp(program):
    # Filter only these two product processes. coturn still needs UDP sockets
    # for the relay-to-relay leg, even when both endpoints connect via TLS.
    lib = ctypes.CDLL("libseccomp.so.2")
    class Comparison(ctypes.Structure):
        _fields_ = [("arg", ctypes.c_uint), ("op", ctypes.c_uint),
                    ("mask", ctypes.c_uint64), ("value", ctypes.c_uint64)]
    lib.seccomp_init.argtypes = [ctypes.c_uint32]
    lib.seccomp_init.restype = ctypes.c_void_p
    lib.seccomp_rule_add_array.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int,
                                           ctypes.c_uint, ctypes.POINTER(Comparison)]
    lib.seccomp_load.argtypes = lib.seccomp_release.argtypes = [ctypes.c_void_p]
    ctx = lib.seccomp_init(0x7fff0000)  # SCMP_ACT_ALLOW
    if not ctx:
        raise RuntimeError("seccomp_init failed")
    try:
        syscall = lib.seccomp_syscall_resolve_name(b"socket")
        for family in (socket.AF_INET, socket.AF_INET6):
            tests = (Comparison * 2)(Comparison(0, 4, family, 0),  # SCMP_CMP_EQ
                                     Comparison(1, 7, 15, socket.SOCK_DGRAM))  # MASKED_EQ
            if lib.seccomp_rule_add_array(ctx, 0x00050000 | errno.EACCES, syscall, 2, tests):
                raise RuntimeError("could not install the UDP socket rule")
        if lib.seccomp_load(ctx):
            raise RuntimeError("could not activate the UDP socket filter")
    finally:
        lib.seccomp_release(ctx)
    for family in (socket.AF_INET, socket.AF_INET6):
        try:
            with socket.socket(family, socket.SOCK_DGRAM):
                raise RuntimeError("UDP socket unexpectedly allowed")
        except PermissionError:
            pass
    os.execv(program[0], program)


def run(args):
    # A working DNS entry (or hosts entry) is needed for each TURN hostname.
    with service(args.signaling, "--relay-only", "--turn-urls=" + args.urls) as (state, profile, _):
        _, grant = issue(state, profile, "test-host")
        events = queue.Queue()
        with ExitStack() as stack:
            def launch(role, binary, mode):
                err = stack.enter_context((args.output / (role + ".stderr")).open("wb"))
                command = [sys.executable, "-B", __file__, "--client-no-udp",
                           binary.resolve(), mode, f"--signaling-config={profile}"]
                env = dict(os.environ)
                if role == "host":
                    env["WRD_HOST_GRANT_FILE"] = str(grant)
                proc = subprocess.Popen(command, env=env, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=err)
                def close():
                    if proc.poll() is None:
                        proc.send_signal(signal.SIGTERM)
                    try:
                        proc.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                    proc.stdin.close()
                    proc.stdout.close()
                stack.callback(close)
                def read_events():
                    for line in proc.stdout:
                        events.put((role, line.decode("utf-8", "replace").strip()))
                    events.put((role, "EOF"))
                threading.Thread(target=read_events, daemon=True).start()
                return proc

            launch("host", args.host, "--host-session")
            owner, ready = events.get(timeout=25)
            if owner != "host" or not re.fullmatch(r"READY [0-9]{12}", ready):
                raise RuntimeError("Host failed registration: " + ready.split()[0])
            viewer = launch("viewer", args.viewer, "--first-frame")
            viewer.stdin.write((ready[6:] + "\n").encode())
            viewer.stdin.flush()
            routes = set()
            confirmed = False
            frame = False
            deadline = time.monotonic() + 110
            while not (routes == {"host", "viewer"} and confirmed and frame):
                role, line = events.get(timeout=max(.1, deadline - time.monotonic()))
                if line.startswith("ICE_SELECTED "):
                    print(role, line, flush=True)
                    if ("policy=relay local=relay remote=relay " not in line or
                            f"transport={args.transport}" not in line.split()):
                        raise RuntimeError("Unexpected selected route")
                    routes.add(role)
                elif role == "host" and line in ("CONSENT_TIMEOUT", "CONSENT_DECLINED"):
                    raise RuntimeError("Local sharing ended with " + line)
                elif role == "host" and line in ("CONSENT_REQUIRED", "CONSENT_ACCEPTED"):
                    print(role, line, flush=True)
                    if line == "CONSENT_ACCEPTED":
                        confirmed = True
                elif role == "viewer" and re.fullmatch(r"FIRST_FRAME [1-9]\d*x[1-9]\d*", line):
                    print(role, line, flush=True)
                    frame = True
                elif line == "EOF" and role == "viewer":
                    if not frame or role not in routes:
                        raise RuntimeError("Viewer exited before the frame/route was verified")
                if time.monotonic() >= deadline:
                    raise RuntimeError("Timed out waiting for consent, relay route or frame")
            print("PASS both clients blocked IPv4/IPv6 UDP, confirmed sharing and first frame",
                  args.transport, flush=True)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--client-no-udp"]:
        exec_without_udp(sys.argv[2:])
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("signaling", "host", "viewer", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--urls", required=True)
    parser.add_argument("--transport", choices=["tcp", "tls"], required=True)
    args = parser.parse_args()
    os.umask(0o077)  # Session diagnostics may include short-lived signaling data.
    args.output.mkdir(parents=True, exist_ok=True)
    run(args)
