"""Host half of a manual two-PC relay test. The customer approves native sharing."""
import argparse
from datetime import datetime
from pathlib import Path
import subprocess
import time

from signaling_fixture import windows_client, post
from verify_apps import DEFAULT_BIN, support_code, user, value, wait, window


def verify(bin_dir, output):
    output.mkdir(parents=True, exist_ok=False)
    route_log = output / "route.log"
    input_log = output / "input.log"
    profile = bin_dir / "signaling.conf"
    host = subprocess.Popen([windows_client(bin_dir, "host"), "--role=host", f"--route-log={route_log}"])
    hwnd = None
    challenge = None
    try:
        hwnd = wait(lambda: window(host), "Host window missing")
        seen_code = None
        previous = None
        limit = time.monotonic() + 900
        while time.monotonic() < limit:
            if host.poll() is not None:
                raise RuntimeError("Host closed")
            code = support_code(hwnd)
            if code and code != seen_code:
                seen_code = code
                print("INVITE", code, flush=True)
            status = value(hwnd, 2105)
            if status != previous:
                previous = status
                print("HOST", status, flush=True)
            if "正在共享" in status:
                break
            time.sleep(.2)
        else:
            raise RuntimeError("Timed out waiting for customer consent")
        script = Path(__file__).with_name("verify_remote_input.ps1")
        with input_log.open("wb") as stream:
            challenge = subprocess.Popen(
                ["pwsh", "-NoProfile", "-STA", "-File", script],
                stdout=stream, stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NO_WINDOW)
        previous = None
        limit = time.monotonic() + 420
        while time.monotonic() < limit:
            route = route_log.read_text().splitlines() if route_log.exists() else []
            if route and route[-1] != previous:
                previous = route[-1]
                print(previous, flush=True)
            evidence = input_log.read_text(encoding="utf-8", errors="replace")
            if "DISPLAY_CHALLENGE_AND_KEYSTROKES_OK" in evidence:
                if "MOUSE_LEFT_CLICK" not in evidence or not route or not all(
                    "policy=relay local=relay" in row for row in route
                ):
                    raise RuntimeError("Input observed without a verified relay-only selected pair")
                break
            if challenge.poll() is not None or host.poll() is not None or "正在共享" not in value(hwnd, 2105):
                raise RuntimeError("Session or challenge ended before input was verified")
            time.sleep(.25)
        else:
            raise RuntimeError("Timed out waiting for remote input")
    finally:
        if challenge is not None and challenge.poll() is None:
            challenge.terminate()
            challenge.wait(timeout=5)
        if hwnd and host.poll() is None:
            user.PostMessageW(hwnd, 0x0010, 0, 0)
        try:
            host.wait(timeout=15)
        except subprocess.TimeoutExpired:
            host.kill()
            host.wait()
    if not seen_code or post(profile, "/assist/claim", seen_code)[0] != 404:
        raise RuntimeError("Used support code was not revoked")
    print("PASS selected TURN route, screen challenge, mouse, keyboard and old-code rejection", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=DEFAULT_BIN / "standalone")
    parser.add_argument("--output", type=Path,
                        default=DEFAULT_BIN / ("turn-session-" + datetime.now().strftime("%Y%m%d-%H%M%S")))
    args = parser.parse_args()
    verify(args.bin.resolve(), args.output.resolve())
