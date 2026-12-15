"""Attended Windows Host checkbox test, with a private broker and native Viewer."""
import argparse
import ctypes as ct
from ctypes import wintypes
from contextlib import contextmanager, ExitStack
import math
from pathlib import Path
import struct
import subprocess
import tempfile
import threading
import time
import uuid
import wave
import winsound

from signaling_fixture import windows_client, broker
from verify_apps import click, support_code, user, wait
from verify_viewer_status import launcher

# Windows Core Audio exposes a separate output meter for each render session.
# This lets the test play a tone on the Host and measure only the Viewer.
def guid(text):
    return (ct.c_ubyte * 16).from_buffer_copy(uuid.UUID(text).bytes_le)


def call(obj, index, *signature):
    table = ct.cast(obj, ct.POINTER(ct.POINTER(ct.c_void_p))).contents
    function = ct.WINFUNCTYPE(ct.c_long, ct.c_void_p, *signature)(table[index])
    def invoke(*args):
        result = function(obj, *args)
        if result < 0:
            raise OSError(f'Core Audio method {index} failed: 0x{result & 0xffffffff:08x}')
    return invoke


@contextmanager
def owned():
    ptr = ct.c_void_p()
    try:
        yield ptr
    finally:
        if ptr:
            call(ptr, 2)()


P = ct.c_void_p
U = ct.c_uint


def peak(pid):
    with ExitStack() as stack:
        devs, dev, mgr, sessions = [stack.enter_context(owned()) for _ in range(4)]
        ct.OleDLL('ole32').CoCreateInstance(
            guid('bcde0395-e52f-467c-8e3d-c4579291692e'), None, 1,
            guid('a95664d2-9614-4f35-a746-de8db63617e6'), ct.byref(devs))
        call(devs, 4, U, U, P)(0, 0, ct.byref(dev))
        call(dev, 3, P, U, P, P)(guid('77aa99a0-1bd6-484f-8bc7-2c654c9a9b6f'), 23, None, ct.byref(mgr))
        call(mgr, 5, P)(ct.byref(sessions))
        count = ct.c_int()
        call(sessions, 3, P)(ct.byref(count))
        levels = [0.0]
        for i in range(count.value):
            with owned() as session, owned() as control, owned() as meter:
                call(sessions, 4, U, P)(i, ct.byref(session))
                call(session, 0, P, P)(guid('bfb7ff88-7239-4fc9-8fa2-07c950be9c6d'), ct.byref(control))
                owner = wintypes.DWORD()
                call(control, 14, P)(ct.byref(owner))
                if owner.value != pid:
                    continue
                call(session, 0, P, P)(guid('c02216f6-8c67-4b5b-9d00-d008e73e0064'), ct.byref(meter))
                level = ct.c_float()
                call(meter, 3, P)(ct.byref(level))
                levels.append(level.value)
        return max(levels)


def measure(viewer, tone, stage):
    winsound.PlaySound(str(tone), winsound.SND_FILENAME | winsound.SND_ASYNC)
    until = time.monotonic() + 2
    level = 0.0
    while time.monotonic() < until:
        if viewer.poll() is not None:
            raise RuntimeError('Viewer exited during the toggle sequence')
        level = max(level, peak(viewer.pid))
        time.sleep(.035)
    print(f'{stage} Viewer PID {viewer.pid} peak={level:.5f}', flush=True)
    return level


def check(folder, profile, tone):
    with ExitStack() as stack:
        host = stack.enter_context(launcher(windows_client(folder, "host"), profile, role="host"))
        code = wait(lambda: support_code(host), 'Host did not get a code')
        click(host, 2112)
        check_box = user.GetDlgItem(host, 2113)
        wait(lambda: user.IsWindowVisible(check_box), 'Checkbox missing from Assistance options')
        checked = lambda: user.SendMessageW(check_box, 0x00F0, 0, 0) == 1
        assert not checked() and not user.IsWindowEnabled(check_box)
        viewer = subprocess.Popen([windows_client(folder, "viewer"), "--role=viewer", '--desktop-session',
                                   f'--signaling-config={profile}'],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL)
        def finish():
            viewer.stdin.close()
            try:
                viewer.wait(timeout=10)
            except subprocess.TimeoutExpired:
                viewer.terminate()
                viewer.wait(timeout=5)
        stack.callback(finish)
        def read_events():
            for raw in viewer.stdout:
                line = raw.decode(errors='replace').strip()
                if line in ('CONSENT_REQUIRED', 'CONNECTED', 'AUDIO_PLAYING') or line.startswith('FIRST_FRAME '):
                    print(line, flush=True)
        threading.Thread(target=read_events, daemon=True).start()
        viewer.stdin.write((code+'\n').encode())
        viewer.stdin.flush()
        print(f'{folder.name} CONFIRM: click Allow sharing on the Windows Host.', flush=True)
        wait(lambda: user.IsWindowEnabled(check_box), 'No consent or audio capability', 90)
        assert not checked()
        # A programmatic click must not grant local consent to capture audio.
        user.SendMessageW(check_box, 0x00F5, 0, 0)
        assert not checked()
        if measure(viewer, tone, 'DEFAULT_OFF') > .001:
            raise RuntimeError('Viewer produced audio before opt-in')
        for stage, enabled in [('FIRST_ON', True), ('OFF', False), ('SECOND_ON', True)]:
            user.ShowWindow(host, 9)
            user.SetForegroundWindow(host)
            print(f'{folder.name} {stage}: click the sound checkbox {"on" if enabled else "off"} on the Host.', flush=True)
            wait(lambda: checked() == enabled, 'Host checkbox did not acknowledge the local action', 180)
            time.sleep(.8)
            level = measure(viewer, tone, stage)
            if (level > .001) != enabled:
                raise RuntimeError(f'{stage}: unexpected Viewer output level {level}')
        print(f'PASS {folder.name} same Viewer, default off / on / off / on', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bin', type=Path, nargs='+', required=True)
    parser.add_argument('--signaling-bin', type=Path, required=True)
    args = parser.parse_args()
    # Python may already have initialized the main thread as an STA.
    ct.OleDLL('ole32').CoInitialize(None)
    try:
        with tempfile.TemporaryDirectory() as tmp:
            tone = Path(tmp)/'tone.wav'
            with wave.open(str(tone), 'wb') as stream:
                stream.setparams((1, 2, 48000, 0, 'NONE', 'not compressed'))
                stream.writeframes(b''.join(struct.pack('<h', round(1600*math.sin(2*math.pi*997*i/48000))) for i in range(48000)))
            with broker(args.signaling_bin.resolve(), Path(tmp), options=(
                    '--listen-address=127.0.0.1', '--advertise-host=127.0.0.1')) as profile:
                for folder in args.bin:
                    check(folder.resolve(), profile, tone)
    finally:
        ct.windll.ole32.CoUninitialize()
