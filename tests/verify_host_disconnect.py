"""Exercise the Windows session process without the launcher's job-kill fallback."""
import argparse
from contextlib import ExitStack
import ctypes
from ctypes import wintypes
from pathlib import Path
import queue
import subprocess
import tempfile
import threading
import time

from signaling_fixture import broker, make_full_invitation, post, wsl_path
from verify_apps import callback, user, wait


def consent_window(pid):
    found = []

    @callback
    def visit(hwnd, unused):
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user.IsWindowVisible(hwnd):
            name = ctypes.create_unicode_buffer(80)
            user.GetClassNameW(hwnd, name, len(name))
            if name.value == "#32770":
                found.append(hwnd)
        return True

    user.EnumWindows(visit, 0)
    return next(iter(found), None)


def cleanup(process):
    if process.stdin and not process.stdin.closed:
        process.stdin.close()
    if process.poll() is None:
        process.terminate()
    process.wait(timeout=10)


def verify(args, profile, mode):
    with ExitStack() as stack:
        errors = stack.enter_context(tempfile.TemporaryFile())
        host = subprocess.Popen([args.host, "--role=host", "--desktop-session", f"--signaling-config={profile}"],
                                cwd=args.host.parent, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=errors)
        stack.callback(cleanup, host)
        messages = queue.Queue()

        def read():
            for raw in host.stdout:
                messages.put(raw.decode("ascii").strip())
            messages.put(None)

        reader = threading.Thread(target=read, daemon=True)
        reader.start()
        seen = set()

        def expect(prefix, timeout):
            deadline = time.monotonic() + timeout
            while True:
                try:
                    line = messages.get(timeout=max(0, deadline - time.monotonic()))
                except queue.Empty:
                    raise RuntimeError(f"Host did not report {prefix.strip()}") from None
                if line is None:
                    raise RuntimeError(f"Host exited before {prefix.strip()}")
                seen.add(line.partition(" ")[0])
                if line.startswith(prefix):
                    return line

        code = expect("READY ", 20).split()[1]
        viewer = None
        if mode != "idle":
            invitation = make_full_invitation(profile, code)
            token = invitation.split("|")[-2]
            assert post(profile, "/assist/ice-policy", token=token)[0] == 200
            viewer = subprocess.Popen(["wsl.exe", "-d", args.distro, "--exec",
                                       args.viewer, "--first-frame", f"--signaling-config={wsl_path(profile)}"],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=subprocess.DEVNULL)
            stack.callback(cleanup, viewer)
            viewer.stdin.write((invitation + "\n").encode("ascii"))
            viewer.stdin.flush()
            expect("CONNECTING", 30)
            if mode == "shared":
                print("CONSENT_REQUEST: click Share on the Windows Host", flush=True)
                expect("CONNECTED", 75)
            else:
                dialog = wait(lambda: consent_window(host.pid), "No native consent window", 6)

        started = time.monotonic()
        if mode == "decline":
            # Native TaskDialog TDM_CLICK_BUTTON, IDNO. Only rejection is automated.
            if not user.PostMessageW(dialog, 0x0400 + 102, 7, 0):
                raise RuntimeError("Could not decline the native confirmation")
        else:
            # Same EOF that App::Stop sends; the process has no parent Job Object.
            host.stdin.close()
        status = host.wait(timeout=8)
        elapsed = time.monotonic() - started
        reader.join(timeout=2)
        while not messages.empty():
            line = messages.get_nowait()
            if line:
                seen.add(line.partition(" ")[0])
        if status != 0:
            errors.seek(0)
            fatal = next((line.decode(errors="replace").strip() for line in errors
                          if b":FATAL:" in line), "")
            raise RuntimeError(f"Host PID {host.pid} exited with {status:#x}. {fatal}")
        assert "REVOKED" in seen, "157 service did not acknowledge revocation"
        assert post(profile, "/assist/claim", code)[0] == 404, "Old code still accepted"
        if viewer:
            assert post(profile, "/assist/ice-policy", token=token)[0] == 401, "Claimed token still valid"
            viewer.wait(timeout=18)
            output = viewer.stdout.read().splitlines()
            assert b"REQUESTING" in output
            if mode != "shared":
                assert "CONNECTED" not in seen and b"CONNECTED" not in output
                assert not any(line.startswith(b"FIRST_FRAME ") for line in output)
        print(f"PASS {mode}: Host PID {host.pid} exited 0 in {elapsed:.2f}s; revoked, old code rejected",
              flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True, type=Path)
    parser.add_argument("--signaling-bin", required=True, type=Path)
    parser.add_argument("--viewer", required=True)
    parser.add_argument("--distro", default="Ubuntu")
    parser.add_argument("--mode", required=True, choices=("idle", "pending", "decline", "shared"))
    args = parser.parse_args()
    args.host = args.host.resolve(strict=True)
    with tempfile.TemporaryDirectory() as temp, broker(args.signaling_bin, Path(temp)) as profile:
        verify(args, profile, args.mode)
