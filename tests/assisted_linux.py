"""Authorized two-endpoint exercises on fresh private Xvfb displays only."""
import json
import os
from pathlib import Path
from types import SimpleNamespace
import time

from assisted import LINUX_TASKS, main, require
from linux_endurance import TimedSession, require_host, require_virtual_display
from linux_file_picker import chooser_for_pid
from verify_assisted import RENEW_HOLD, review_overlap
from verify_linux_calls import PendingFile, connected, finish_call, input_probe
from verify_linux_host_launcher import control
from verify_linux_shell import Atspi, conversation_text, descendants, wait, window_for_pid
from verify_linux_soak import environment, isolate


PROGRAMS = {"host": "wRemoteDesktop", "viewer": "wRemoteDesktop", "server": "wRDSignaling"}


class AssistedSession(TimedSession):
    def __init__(self, run, *args, **kwargs):
        self.run = run
        self.events = []
        super().__init__(*args, **kwargs, guard=run.check)

    def tick(self):
        self.run.check()
        super().tick()

    def log(self, event, **data):
        data.setdefault("seconds", round(self.elapsed(), 2))
        row = dict(event=event, round=self.number, host_index=self.index, **data)
        self.events.append(row)
        self.run.log(**row)
        if event == "prompt":
            self.run.step = "reminder-button"

            def available():
                self.run.check()
                dialog = window_for_pid(self.host_pid, "远程协助 · 继续共享")
                button = control(dialog, Atspi.Role.PUSH_BUTTON, "继续共享") if dialog else None
                if button and button.get_state_set().contains(Atspi.StateType.SENSITIVE):
                    require_host(button, self.host_pid, self.binary)
                    return True

            wait(available, "Reminder button unavailable", 8)
            self.run.log("button_ready", after_prompt_ms=round((self.elapsed() - self.prompt) * 1000))
            self.run.step = "expire" if self.expire else "renew"


def history(pid):
    panel = window_for_pid(pid, "会话沟通")
    if panel:
        return conversation_text(next((n for n in descendants(panel)
                                       if n.get_name() == "会话记录"), None))
    return ""


def receipts(run, session, viewer):
    for number, message in enumerate(("自动验收", "test-message"), 1):
        run.check()
        viewer.send(json.dumps(dict(op="send", text=message, sequence=number)))
        require(viewer.expect("ACK ") == "ACK send", "chat-receipt")
        wait(lambda: history(session.host_pid).count(message) == 1, "Missing Host message")
        session.log("receipt", sequence=number)


def overlap(run, session, host, viewer, args, offer):
    run.step = "waiting-for-reminder"
    session.hold(lambda: host.process.poll() is not None)
    if not args.expire:
        receipts(run, session, viewer)
    run.check()
    finish_call(session, host, viewer)
    offer.check_disk()
    session.log("file_not_saved")
    run.log("verified", **review_overlap(run.task, session.events))


def files(run, session, host, viewer, offer):
    """Verify that synthetic Host actions cannot decide a live file request."""
    run.step = "pending-file"
    pid = session.host_pid
    run.check()
    offer.offer()
    session.input(True)
    for label in ("拒绝", "选择保存位置…"):
        offer.verify()
        panel = window_for_pid(pid, "会话沟通")
        button = control(panel, Atspi.Role.PUSH_BUTTON, label)
        require(button and button.get_state_set().contains(Atspi.StateType.SENSITIVE), "inactive-button")
        require_host(button, pid, run.paths["host"])
        run.check()
        require(button.do_action(0), "action-unavailable")
        time.sleep(.5)
        require(offer.matches(True) and not chooser_for_pid(pid, "接收文件 · 请选择一个新文件名"),
                "unexpected-host-decision")
        offer.check_disk()
    run.log("local_decision_required")
    run.check()
    offer.withdraw()
    session.input(False)
    offer.check_disk()
    run.log("withdrawn", saved=False)
    receipts(run, session, viewer)
    run.check()
    finish_call(session, host, viewer)
    offer.check_disk()
    run.log("verified", withdrawals=1, receipts=2)


def exercise(run, root):
    require_virtual_display()
    state = root / "session"
    state.mkdir(mode=0o700)
    os.environ.update(environment(state))
    import gi
    gi.require_version("Gtk", "3.0")
    gi.require_version("Gdk", "3.0")
    from gi.repository import Gtk
    Gtk.init([])
    Atspi.init()
    expire = run.task == "expire"
    args = SimpleNamespace(signaling_bin=run.paths["server"].parent,
                           prefer_codec=None, receive_mbps=None, playback=None,
                           reminder_minutes=30, renewals=int(run.task == "renew"),
                           hold=RENEW_HOLD if run.task == "renew" else 0, motion=0, expire=expire,
                           file_overlap="expire" if expire else "continue-first")
    run.step = "connect"
    first, second = run.paths["host"], run.paths["viewer"]
    with connected(state, first, second, args, guard=run.check) as (stack, host, viewer, start):
        pid = host.process.pid
        require(viewer.viewer_pid and Path(f"/proc/{viewer.viewer_pid}/exe").samefile(second),
                "unexpected-viewer")
        run.check()
        offer = PendingFile(viewer, pid, state / "peer")
        session = AssistedSession(run, args, 1, 0, pid, viewer.viewer_pid, first, start,
                                  check_input=input_probe(stack, viewer),
                                  file_offer=offer if run.task != "files" else None)
        if run.task == "files":
            files(run, session, host, viewer, offer)
        else:
            overlap(run, session, host, viewer, args, offer)
    run.log("session_closed")


if __name__ == "__main__":
    main(exercise, LINUX_TASKS, PROGRAMS, prepare=isolate)
