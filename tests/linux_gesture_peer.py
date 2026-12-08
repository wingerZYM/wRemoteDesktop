"""Drive only the real GTK Viewer on the integration test's private X11 display."""
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile

from verify_linux_host_launcher import click, control
from verify_linux_shell import Atspi, descendants, wait, window, window_for_pid


def main(viewer_path, profile, xdotool):
    files = tempfile.TemporaryDirectory(prefix="wrd-viewer-")
    config = Path(files.name) / "wRD"
    config.mkdir()
    (config / "language").write_text("zh-CN")
    launcher = subprocess.Popen([viewer_path, "--signaling-config=" + profile],
                                env={**os.environ, "XDG_CONFIG_HOME": files.name,
                                     "GDK_BACKEND": "x11", "GDK_SCALE": "1"})
    try:
        Atspi.init()
        version = subprocess.check_output([viewer_path, "--version"], text=True).split()[1]
        launcher_title = f"远程桌面 · 控制端 v{version}"
        launcher_window = wait(lambda: window(launcher, launcher_title, with_chromium=True),
                               "Original GTK launcher missing")
        entry = control(launcher_window, Atspi.Role.TEXT)
        button = control(launcher_window, Atspi.Role.PUSH_BUTTON, "连接")
        children = Path(f"/proc/{launcher.pid}/task/{launcher.pid}/children")

        def check_window():
            current = window(launcher, launcher_title, with_chromium=True)
            if not current or current.path != launcher_window.path:
                raise RuntimeError("Original GTK launcher was closed or replaced")

        def session_pid():
            for child in children.read_text().split():
                proc = Path("/proc") / child
                try:
                    if (b"--viewer-session" in (proc / "cmdline").read_bytes().split(b"\0")
                            and (proc / "exe").samefile(viewer_path)):
                        return int(child)
                except FileNotFoundError:
                    continue

        def connect(code, previous_pid=None):
            check_window()
            assert entry.set_text_contents(code)
            click(launcher_window, "连接")
            pid = wait(session_pid, "No session child for the new code")
            if pid == previous_pid:
                raise RuntimeError("New code reused the previous Viewer session")

            def first_frame():
                for node in descendants(launcher_window):
                    if node.get_role() == Atspi.Role.LABEL:
                        match = re.fullmatch(r"已显示远程桌面 ([1-9][0-9]*x[1-9][0-9]*)", node.get_name())
                        if match:
                            return match[1]
                if not Path(f"/proc/{pid}").exists():
                    raise RuntimeError("Viewer session exited before first frame")

            size = wait(first_frame, "No decoded frame in the GTK launcher", 100)
            wait(lambda: window_for_pid(pid, f"远程桌面 · v{version}", with_chromium=True),
                 "No native video window for this session")
            assert button.get_name() == "断开连接"
            print(f"FIRST_FRAME {size} launcher={launcher.pid}:{launcher_window.path} child={pid}",
                  flush=True)
            return pid

        viewer_pid = connect(sys.stdin.buffer.readline().decode("ascii").strip())

        def xdo(*args):
            return subprocess.check_output([xdotool, *map(str, args)], text=True, timeout=8)

        for raw in sys.stdin.buffer:
            request = json.loads(raw)
            if request["op"] == "idle":
                wait(lambda: not Path(f"/proc/{viewer_pid}").exists(), "Old session still alive", 30)
                check_window()
                wait(lambda: button.get_name() == "连接" and
                     entry.get_state_set().contains(Atspi.StateType.SENSITIVE),
                     "Original GTK launcher did not return to Connect")
                print(f"LAUNCHER_IDLE launcher={launcher.pid}:{launcher_window.path} "
                      f"old_child={viewer_pid}", flush=True)
                continue
            if request["op"] == "connect":
                viewer_pid = connect(request["code"], previous_pid=viewer_pid)
                continue
            if request["op"] in ("offer", "accept"):
                from linux_file_picker import transfer
                sending = request["op"] == "offer"
                path = Path(files.name) / ("from-linux.bin" if sending else "saved-on-linux.bin")
                if sending:
                    path.write_bytes(hashlib.shake_256(b"Linux fixture").digest(512017))
                request["path"] = str(path)
                request["viewer_title"] = title
                transfer(viewer_pid, xdo, request)
                if not sending:
                    wait(lambda: path.exists(), "Linux did not publish received file")
                    if hashlib.sha256(path.read_bytes()).hexdigest() != request["sha256"]:
                        raise RuntimeError("Linux received different file contents")
            elif request["op"] in ("space", "Return"):
                xdo("key", request["op"])
            elif request["op"] == "prepare":
                video_xid, = xdo("search", "--onlyvisible", "--all", "--pid", viewer_pid,
                                 "--name", r"^远程桌面 · v[0-9]+\.[0-9]+\.[0-9]+ \([1-9][0-9]*\)$").splitlines()
                xdo("windowraise", video_xid)
                xdo("windowsize", "--sync", video_xid, 900, 700)
                xdo("windowfocus", "--sync", video_xid)
                geometry = dict(line.split("=") for line in
                                xdo("getwindowgeometry", "--shell", video_xid).splitlines())
                title = xdo("getwindowname", video_xid).strip()
                video_window = wait(lambda: window_for_pid(viewer_pid, title), "No accessible video window")
                bar = next(n for n in descendants(video_window) if n.get_role() == Atspi.Role.MENU_BAR)
                bounds = bar.get_extents(Atspi.CoordType.SCREEN)
                canvas_y = bounds.y + bounds.height - int(geometry["Y"])
                width, height = int(geometry["WIDTH"]), int(geometry["HEIGHT"]) - canvas_y
                fw, fh = request["frame"]
                scale = min(1, width / fw, height / fh)
                vw, vh = int(fw * scale), int(fh * scale)
            elif request["op"] == "release":
                xdo("mouseup", 1)
            else:
                def move(point):
                    x = (width - vw) // 2 + round(point[0] * (vw - 1))
                    y = canvas_y + (height - vh) // 2 + round(point[1] * (vh - 1))
                    xdo("mousemove", "--window", video_xid, x, y)
                move(request["point"])
                if request["op"] == "press":
                    xdo("mousedown", 1)
                elif request["op"] == "move":
                    pass
                elif request["op"] == "select":
                    xdo("click", 1, "sleep", "0.15", "key", "--delay", 80, "ctrl+a")
                elif request["op"] in ("right", "click"):
                    xdo("click", 3 if request["op"] == "right" else 1)
                else:
                    raise ValueError(f"Unknown gesture: {request['op']}")
            print("ACK", flush=True)
    finally:
        if launcher.poll() is None:
            launcher.terminate()
        launcher.wait(timeout=10)
        files.cleanup()


if __name__ == "__main__":
    main(*sys.argv[1:])
