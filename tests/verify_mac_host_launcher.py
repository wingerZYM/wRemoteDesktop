"""Check the Finder launch path in a logged-in, non-console macOS GUI session."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time


def preflight():
    # Match HasMacGraphicSession in host/mac/host_platform.mm. The absence of
    # a shareable desktop alone also describes a plain SSH login.
    security = ctypes.CDLL('/System/Library/Frameworks/Security.framework/Security')
    session = ctypes.c_uint32()
    attributes = ctypes.c_uint32()
    result = security.SessionGetInfo(ctypes.c_uint32(-1), ctypes.byref(session),
                                     ctypes.byref(attributes))
    if result:
        raise RuntimeError(f'SessionGetInfo failed ({result})')
    graphic = bool(attributes.value & 0x0010)  # sessionHasGraphicAccess
    console = os.stat('/dev/console').st_uid == os.geteuid()
    print(json.dumps(dict(graphic_access=graphic, console_user=console)), flush=True)
    if not graphic or console:
        raise SystemExit(77)


def wait_for(read, message):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        result = read()
        if result:
            return result
        time.sleep(.1)
    raise RuntimeError(message)


def launcher_pid(binary):
    rows = subprocess.check_output(['ps', '-U', str(os.geteuid()), '-o', 'pid=,comm='],
                                   text=True).splitlines()
    for row in rows:
        pid, command = row.strip().split(None, 1)
        if command == str(binary):
            return int(pid)
    return None


def verify(source):
    with tempfile.TemporaryDirectory(prefix='wrd-launcher-') as directory:
        # LaunchServices may canonicalize the /var symlink in the process path.
        tmp = Path(directory).resolve()
        bundle = tmp / 'wRemoteDesktop.app'
        shutil.copytree(source, bundle, symlinks=True)
        binary = bundle / 'Contents/MacOS/wRemoteDesktop'
        subprocess.run(['codesign', '--verify', '--deep', '--strict', bundle], check=True)
        status = tmp / 'permissions.txt'
        subprocess.run(['open', '-ng', '-a', bundle, '--stdout', status,
                        '--args', '--check-permissions'], check=True)
        perms = wait_for(lambda: status.is_file() and status.read_text().strip(),
                         'GUI permission probe did not run')
        if not re.fullmatch(r'desktop=0 screen_recording=[01] accessibility=[01]', perms):
            raise RuntimeError(f'This regression requires a non-shareable desktop, got {perms}')
        # A second untargeted launch of the same bundle could reuse the probe.
        wait_for(lambda: launcher_pid(binary) is None, 'Permission probe did not exit')
        for role in ([], ["--role=viewer"], ["--role=host"]):
            launch(bundle, binary, role, perms)


def launch(bundle, binary, role, perms):
    subprocess.run(['open', '-ng', '-a', bundle] + (['--args', *role] if role else []), check=True)
    try:
        pid = wait_for(lambda: launcher_pid(binary), 'Launcher quit before opening its window')
        # WindowServer exposes the owning PID, layer and bounds without
        # granting the test access to window contents or to Accessibility.
        script = """
ObjC.import('CoreGraphics')
function run(args) {
    const windows = ObjC.deepUnwrap(ObjC.castRefToObject($.CGWindowListCopyWindowInfo(0, 0)));
    return windows.some(w => w.kCGWindowOwnerPID == Number(args[0]) &&
        w.kCGWindowLayer == 0 && w.kCGWindowBounds.Width > 100 &&
        w.kCGWindowBounds.Height > 100);
}
"""
        def window_exists():
            result = subprocess.check_output(['osascript', '-l', 'JavaScript',
                                              '-e', script, str(pid)], text=True)
            return result.strip() == 'true'

        wait_for(window_exists, 'WindowServer did not register a launcher window')
        time.sleep(2)
        if launcher_pid(binary) != pid or not window_exists():
            raise RuntimeError('launcher window disappeared after launch')
        children = subprocess.run(['pgrep', '-P', str(pid), '-x', 'wRemoteDesktop'],
                                  capture_output=True)
        if children.returncode != 1:
            raise RuntimeError('Unexpected session child on a non-shareable desktop')
        print('PASS Finder launch, no session child', role, perms)
    finally:
        pid = launcher_pid(binary)
        if pid:
            os.kill(pid, signal.SIGTERM)
            wait_for(lambda: launcher_pid(binary) is None, 'Test launcher did not exit')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    command = parser.add_mutually_exclusive_group(required=True)
    command.add_argument('--app', type=Path)
    command.add_argument('--preflight', action='store_true',
                         help='Check the calling session without launching the app')
    parser.add_argument('--mac', help='SSH destination for a read-only preflight')
    args = parser.parse_args()
    if args.mac is not None:
        if not args.preflight or not re.fullmatch(r'[a-zA-Z0-9_][a-zA-Z0-9_@.-]*', args.mac):
            parser.error('Use --mac with --preflight and a valid SSH destination')
        probe = subprocess.run(['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10',
                                args.mac, 'python3 -B - --preflight'],
                               input=Path(__file__).read_bytes(), timeout=30)
        sys.exit(probe.returncode)
    preflight()
    if args.app:
        verify(args.app.resolve(strict=True))
