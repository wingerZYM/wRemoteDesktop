"""Operate the real GTK file dialogs on the test's private X display."""
import time
from pathlib import Path

from verify_linux_shell import Atspi, descendants, wait, window_for_pid


def chooser(viewer, title):
    return chooser_for_pid(viewer.pid, title)


def chooser_for_pid(pid, title):
    # The sender's status label has the same name as the native chooser.
    desktop = Atspi.get_desktop(0)
    for index in range(desktop.get_child_count()):
        app = desktop.get_child_at_index(index)
        if app.get_process_id() == pid:
            return next((node for node in descendants(app)
                         if node.get_role() in (Atspi.Role.DIALOG, Atspi.Role.FILE_CHOOSER)
                         and node.get_name() == title), None)
    return None


def transfer(pid, xdo, request):
    def activate(title, name):
        dialog = wait(lambda: window_for_pid(pid, title), title)
        node = wait(lambda: next((n for n in descendants(dialog)
                                  if n.get_name() == name and
                                  n.get_state_set().contains(Atspi.StateType.SHOWING) and
                                  n.get_state_set().contains(Atspi.StateType.SENSITIVE)), None), name)
        if not node.do_action(0):
            raise RuntimeError("Cannot activate " + name)

    path = Path(request["path"])
    sending = request["op"] == "offer"
    viewer_title = request["viewer_title"]
    view = wait(lambda: window_for_pid(pid, viewer_title), "No Viewer")
    menu = next((n for n in descendants(view) if n.get_name().startswith("会话沟通")
                 and n.get_state_set().contains(Atspi.StateType.SHOWING)), None)
    if menu:
        viewer_title = "会话沟通"
        panel = window_for_pid(pid, viewer_title)
        if not panel or not panel.get_state_set().contains(Atspi.StateType.SHOWING):
            if not menu.do_action(0):
                raise RuntimeError("Could not open the conversation")
        view = wait(lambda: window_for_pid(pid, viewer_title), "No conversation window")
    if sending:
        activate(viewer_title, "发送文件…")
        title = "选择要发送的单个文件"
    elif menu:
        offer = f"{request['name']}\n{request['size']} 字节"
        def offered():
            return any(n.get_role() == Atspi.Role.LABEL and
                       offer in n.get_name() for n in descendants(view))
        wait(offered, "Wrong incoming file")
        if path.exists():
            raise RuntimeError("Destination already exists")
        activate(viewer_title, "选择保存位置…")
        title = "接收文件 · 请选择一个新文件名"
    else:
        dialog = wait(lambda: window_for_pid(pid, "wRD · 接收文件"), "No incoming file")
        offer = f"对方希望发送 {request['name']}（{request['size']} 字节）"
        if not any(n.get_name() == offer for n in descendants(dialog)) or path.exists():
            raise RuntimeError("Unexpected filename, size or existing destination")
        activate("wRD · 接收文件", "选择保存位置…")
        title = "接收文件 · 请选择一个新文件名"
    wait(lambda: chooser_for_pid(pid, title), title)
    wid = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", pid, "--name", "^" + title + "$").strip()
    xdo("windowfocus", "--sync", wid)
    xdo("key", "ctrl+l")
    time.sleep(.32)
    xdo("key", "ctrl+a")
    xdo("type", "--clearmodifiers", str(path))
    time.sleep(.4)
    # Enter confirms the location entry and makes GTK resolve the typed path.
    if xdo("getwindowfocus").strip() != wid:
        raise RuntimeError("GTK chooser lost focus")
    xdo("key", "Return")
    wait(lambda: chooser_for_pid(pid, title) is None, "File chooser remained open")
