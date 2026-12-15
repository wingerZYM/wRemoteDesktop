"""Run on the Windows Host. Decode its shared desktop on a Mac over SSH."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import re
import subprocess
import tempfile
import threading

from mac_app_fixture import staged_mac_app
from signaling_fixture import bad_profile, broker
from verify_apps import awaiting_host_consent, child_pids, support_code, user, value, wait, window
from verify_host_disconnect import consent_window


@contextmanager
def mac_viewer(args):
    with staged_mac_app(args) as (command, binary):
        def run(code, profile):
            subprocess.run(command("cat > signaling.conf"),
                           input=profile.read_bytes(), timeout=20, check=True)
            result = subprocess.run(command(f"{binary} --role=viewer --first-frame"),
                                    input=(code + "\n").encode("ascii"),
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=150)
            # Remoting logs signaling payloads to stderr. Only expose startup failures.
            if result.returncode:
                for line in result.stderr.decode(errors="replace").splitlines():
                    if ":FATAL:" in line or line.startswith("dyld["):
                        print(line, flush=True)
            return result.returncode, result.stdout.decode().splitlines()
        yield run


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    parser.add_argument("--signaling-bin", required=True, type=Path)
    parser.add_argument("--address", required=True, help="Windows IP reachable from the Mac")
    parser.add_argument("--package", required=True, type=Path, help="Release archive for this Mac")
    parser.add_argument("--mac", required=True, help="Mac SSH hostname or alias")
    parser.add_argument("--wsl-distro", help="resolve the SSH alias using this WSL distribution")
    parser.add_argument("--consent-only", action="store_true",
                        help="close the Host at the consent prompt and check that no frame arrives")
    args = parser.parse_args()
    with mac_viewer(args) as run, tempfile.TemporaryDirectory() as tmp, broker(
            args.signaling_bin.resolve(), Path(tmp),
            options=("--listen-address=" + args.address, "--advertise-host=" + args.address)) as profile:
        host = subprocess.Popen([str(args.host.resolve()), "--role=host", f"--signaling-config={profile}"])
        hwnd = None
        stop = threading.Event()
        consent = threading.Event()
        watcher = None
        try:
            hwnd = wait(lambda: window(host), "Windows Host window missing")
            code = wait(lambda: support_code(hwnd), "Windows Host did not register")
            result, lines = run(code, bad_profile(profile))
            if result != 2 or lines != ["PIN_MISMATCH"]:
                raise RuntimeError(f"Pin rejection failed: {result}, {lines}")
            print("PASS Mac rejected an incorrect certificate fingerprint", flush=True)

            def observe():
                while not stop.wait(0.1):
                    text = value(hwnd, 2105)
                    sharing = "正在共享" in text
                    prompt = awaiting_host_consent(text) and any(
                        consent_window(pid) for pid in child_pids(host.pid, args.host.name))
                    if prompt or sharing:
                        consent.set()
                        if args.consent_only:
                            user.PostMessageW(hwnd, 0x0010, 0, 0)
                        elif prompt:
                            print("AWAITING local Windows Share confirmation", flush=True)
                        return
            watcher = threading.Thread(target=observe)
            watcher.start()
            result, lines = run(code, profile)
            if not consent.is_set() or "REQUESTING" not in lines:
                raise RuntimeError(f"Did not reach native Host consent: {result}, {lines}")
            if args.consent_only:
                if not result or any(s == "CONNECTED" or s.startswith("FIRST_FRAME ") for s in lines):
                    raise RuntimeError(f"Unexpected connection before consent: {result}, {lines}")
                print("PASS closing the consent request ended the session without a frame")
            else:
                frames = [s for s in lines if re.fullmatch(r"FIRST_FRAME [1-9]\d*x[1-9]\d*", s)]
                if result or len(frames) != 1 or "CONNECTED" not in lines:
                    raise RuntimeError(f"Mac did not decode the shared desktop: {result}, {lines}")
                print("PASS macOS decoded Windows desktop:", frames[0])
        finally:
            stop.set()
            if watcher:
                watcher.join()
            if hwnd and host.poll() is None:
                user.PostMessageW(hwnd, 0x0010, 0, 0)
            try:
                host.wait(timeout=10)
            except subprocess.TimeoutExpired:
                host.terminate()
                host.wait(timeout=5)


if __name__ == "__main__":
    main()
