"""Exercise cancellation, disconnect and reconnect in the same Windows Viewer window."""
import argparse
import ctypes
from ctypes import wintypes
from pathlib import Path
from tempfile import TemporaryDirectory

from signaling_fixture import broker, post
from verify_apps import child_pids, click, enter, support_code, user, value, video_window, wait
from verify_host_disconnect import consent_window
from verify_viewer_status import launcher


def owner(hwnd):
    pid = wintypes.DWORD()
    user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    return pid.value


def verify(host_exe, viewer_exe, profile, share):
    with launcher(host_exe, profile, role="host") as host, launcher(viewer_exe, profile) as viewer:
        host_pid, viewer_pid = owner(host), owner(viewer)
        used = set()
        for attempt in range(3 if share else 2):
            accept = share and attempt > 0
            if attempt:
                # A normal disconnect can trigger automatic renewal. After an
                # interrupted request the Host may instead enable its renew button.
                wait(lambda: support_code(host) or (not child_pids(host_pid, host_exe.name)
                     and user.IsWindowEnabled(user.GetDlgItem(host, 2104))), "Host did not return to idle")
                if not support_code(host):
                    click(host, 2104)
            code = wait(lambda: s if (s := support_code(host)) and s not in used else None,
                        "Host did not publish a fresh code")
            used.add(code)
            enter(viewer, code)
            assert value(viewer, 2101) == code and value(viewer, 2102) in ("连接", "连接对方")
            click(viewer, 2102)
            wait(lambda: value(viewer, 2105) == "等待对方确认共享。", "Viewer did not reach consent")
            assert value(viewer, 2102) == "取消连接"
            children = child_pids(host_pid, host_exe.name)
            assert len(children) == 1
            child = children.pop()
            wait(lambda: consent_window(child), "Host consent dialog not visible")
            if accept:
                print(f"SHARE {attempt}/2 | 请在 Windows Host 点共享", flush=True)
                frame = wait(lambda: s if (s := value(viewer, 2105)).startswith("已显示远程桌面 ") else None,
                             "Viewer did not receive a desktop frame", 75)
                video = wait(lambda: video_window(viewer_pid), "Viewer video window missing")
                assert user.IsWindowVisible(video) and value(viewer, 2102) == "断开连接"
                print(frame, flush=True)
            else:
                print("PENDING | Viewer will withdraw the request", flush=True)
            assert user.IsWindowEnabled(user.GetDlgItem(viewer, 2102))
            click(viewer, 2102)
            expected = "已断开连接。" if accept else "本次连接请求已取消。"
            wait(lambda: value(viewer, 2105) == expected, "Viewer did not return to idle", 15)
            wait(lambda: not consent_window(child) and child not in child_pids(host_pid, host_exe.name),
                 "Host did not end the old session", 20)
            assert post(profile, "/assist/claim", code)[0] == 404, "Previous code still valid"
            assert owner(viewer) == viewer_pid and not child_pids(viewer_pid, viewer_exe.name)
            assert value(viewer, 2102) in ("连接", "连接对方") and value(viewer, 2101) == ("" if accept else code)
            style = user.GetWindowLongW(user.GetDlgItem(viewer, 2101), -16)  # GWL_STYLE
            assert not (style & 0x0800), "Invitation is still read-only"  # ES_READONLY
            print(f"PASS {expected} Host and Viewer session processes exited; old code rejected", flush=True)
        if share:
            print("PASS Same Viewer window received a second first frame with a new code", flush=True)
        else:
            print("PASS Same Viewer window used two different codes to reach and withdraw consent", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--viewer", type=Path, required=True)
    parser.add_argument("--signaling-bin", type=Path, required=True)
    parser.add_argument("--wait-for-share", action="store_true", help="requires two local Host approvals")
    args = parser.parse_args()
    user.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
    user.IsWindowVisible.argtypes = [wintypes.HWND]
    options = ("--listen-address=127.0.0.1", "--advertise-host=127.0.0.1")
    with TemporaryDirectory() as tmp, broker(args.signaling_bin, Path(tmp), options=options) as profile:
        verify(args.host.resolve(), args.viewer.resolve(), profile, args.wait_for_share)
