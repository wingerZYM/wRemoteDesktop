"""Use the Linux ELF in WSL to receive a real desktop frame from a Windows Host."""
import argparse
from pathlib import Path
import re
import subprocess
import threading
from tempfile import TemporaryDirectory

from signaling_fixture import windows_client, bad_profile, broker, wsl_path

from verify_apps import awaiting_host_consent, DEFAULT_BIN, user, value, wait, window, support_code


def run_viewer(command, invitation, timeout):
    # WSL startup diagnostics on stderr are separate from the session protocol.
    result = subprocess.run(command, input=(invitation + "\n").encode("ascii"),
                            stdout=subprocess.PIPE, timeout=timeout)
    return result.returncode, result.stdout.decode("ascii").splitlines()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, default=windows_client(DEFAULT_BIN, "host"))
    parser.add_argument("--signaling-bin", type=Path, help="Directory containing the signaling service")
    parser.add_argument("--viewer", required=True, help="Absolute path to the ELF inside WSL")
    parser.add_argument("--distro", default="Ubuntu")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--pin-only", action="store_true")
    mode.add_argument("--signaling-only", action="store_true", help="End at the native consent request")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp, broker(args.signaling_bin or args.host.resolve().parent, Path(tmp)) as profile:
        verify(args, profile)


def verify(args, profile):
    cmd = ["wsl.exe", "-d", args.distro, "--exec", args.viewer, "--first-frame"]
    host = subprocess.Popen([str(args.host.resolve()), "--role=host", f"--signaling-config={profile}"], cwd=args.host.resolve().parent)
    stop = threading.Event()
    watcher = None
    hwnd = None
    try:
        hwnd = wait(lambda: window(host), "Windows Host window missing")
        invite = wait(lambda: support_code(hwnd),
                      "Host did not generate an invitation")
        code, lines = run_viewer(cmd + [f"--signaling-config={wsl_path(bad_profile(profile))}"], invite, 45)
        if code != 2 or lines != ["PIN_MISMATCH"]:
            raise RuntimeError(f"Expected pin rejection before requesting a session, got {code} {lines}")
        print("PASS Linux Viewer rejected the wrong certificate fingerprint", flush=True)
        if args.pin_only:
            return

        requested = threading.Event()
        def observe_host():
            while not stop.wait(0.1):
                status = value(hwnd, 2105)
                if awaiting_host_consent(status) or (not args.signaling_only and "正在共享" in status):
                    requested.set()
                    if args.signaling_only:
                        user.PostMessageW(hwnd, 0x0010, 0, 0)
                    else:
                        print("Windows Host received the request. Please click Share on the Host.", flush=True)
                    return

        watcher = threading.Thread(target=observe_host)
        watcher.start()
        code, lines = run_viewer(cmd + [f"--signaling-config={wsl_path(profile)}"], invite, 140)
        if args.signaling_only:
            if not requested.is_set() or "REQUESTING" not in lines:
                raise RuntimeError("Linux Viewer did not reach Windows consent")
            if code == 0 or "CONNECTED" in lines or any(line.startswith("FIRST_FRAME ") for line in lines):
                raise RuntimeError(f"Viewer received a session without Windows consent: {lines}")
            print("PASS Windows Host closed before consent; Linux Viewer never connected or received a frame", flush=True)
            return
        frames = [line for line in lines if re.fullmatch(r"FIRST_FRAME [1-9]\d*x[1-9]\d*", line)]
        if code or len(frames) != 1 or "REQUESTING" not in lines:
            raise RuntimeError(f"Expected a decoded Windows frame, got {code} {lines}")
        print("PASS Linux Viewer decoded the Windows desktop:", frames[0], flush=True)
    finally:
        stop.set()
        if watcher:
            watcher.join()
        if host.poll() is None:
            if hwnd:
                user.PostMessageW(hwnd, 0x0010, 0, 0)
            try:
                host.wait(timeout=12 if hwnd else 1)
            except subprocess.TimeoutExpired:
                host.terminate()
                host.wait(timeout=5)


if __name__ == "__main__":
    main()
