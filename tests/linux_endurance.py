"""Observe the real periodic consent UI only inside this run's private Xvfb."""
import json
import os
from pathlib import Path
import re
import time

from session_endurance import GRACE_SECONDS
from verify_linux_host_launcher import click
from verify_linux_shell import wait, window_for_pid


def require_virtual_display():
    # xvfb-run launches Xvfb and dbus-run-session as siblings. Matching a
    # display number somewhere in /proc would also accept an unrelated server.
    display = os.environ.get("DISPLAY", "")
    auth = os.environ.get("XAUTHORITY", "")
    if not re.fullmatch(r":[1-9]\d*", display) or not auth:
        raise RuntimeError("Expected private Xvfb")
    bus = Path("/proc") / str(os.getppid())
    wrapper = (bus / "stat").read_text().rsplit(")", 1)[1].split()[1]
    children = Path(f"/proc/{wrapper}/task/{wrapper}/children").read_text().split()
    for child in children:
        proc = Path("/proc") / child
        try:
            if (proc / "comm").read_text().strip() != "Xvfb":
                continue
            cmd = (proc / "cmdline").read_bytes().split(b"\0")
            if (cmd[1] == os.fsencode(display) and b"-auth" in cmd
                    and cmd[cmd.index(b"-auth") + 1] == os.fsencode(auth)):
                return
        except OSError:
            continue
    raise RuntimeError("Refusing to operate outside this test's Xvfb")


def require_host(dialog, pid, binary):
    require_virtual_display()
    proc = Path("/proc") / str(pid)
    argv = (proc / "cmdline").read_bytes().split(b"\0")
    env = (proc / "environ").read_bytes().split(b"\0")
    if (dialog.get_process_id() != pid or not (proc / "exe").samefile(binary)
            or not {b"--desktop-session", b"--role=host"}.issubset(argv)
            or any(os.fsencode(f"{key}={os.environ[key]}") not in env
                   for key in ("DISPLAY", "XAUTHORITY"))):
        raise RuntimeError("Unexpected Host prompt owner")


def confirm(dialog, pid, binary, label, *, guard=None):
    require_host(dialog, pid, binary)
    if guard:
        from verify_linux_host_launcher import Atspi, control

        def sensitive():
            guard()
            button = control(dialog, Atspi.Role.PUSH_BUTTON, label)
            return button if button and button.get_state_set().contains(Atspi.StateType.SENSITIVE) else None

        button = wait(sensitive, "Host button unavailable")
        require_host(button, pid, binary)
        guard()
        if not button.do_action(0):
            raise RuntimeError("Host confirmation failed")
        return
    # click waits for a sensitive button, including the activation delay on 159.
    click(dialog, label)


def resources(pid):
    directory = Path("/proc") / str(pid)
    fields = dict(line.split(":", 1) for line in (directory / "status").read_text().splitlines())
    return dict(rss_kib=int(fields["VmRSS"].split()[0]), anon_kib=int(fields["RssAnon"].split()[0]),
                swap_kib=int(fields["VmSwap"].split()[0]) if "VmSwap" in fields else None,
                threads=int(fields["Threads"]), fds=len(list((directory / "fd").iterdir())))


def report(event, **data):
    print(json.dumps(dict(event=event, **data)), flush=True)


def process_state(pid):
    try:
        state = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()[0]
    except FileNotFoundError:
        return "reaped"
    return "awaiting_reap" if state == "Z" else "running"


class TimedSession:
    def __init__(self, args, number, index, host_pid, viewer_pid, binary, start,
                 *, launchers=(), check_input=None, check_status=None, file_offer=None, guard=None):
        self.guard = guard
        self.start = start
        self.number = number
        self.index = index
        self.host_pid = host_pid
        self.viewer_pid = viewer_pid
        self.binary = binary
        self.launchers = launchers
        self.check_status = check_status
        self.check_input = check_input
        self.file = file_offer
        self.overlap = getattr(args, "file_overlap", None)
        self.offered = False
        self.late_check = False
        self.expire = args.expire
        self.interval = args.reminder_minutes * 60
        self.duration = self.interval + GRACE_SECONDS if args.expire else args.hold or args.motion
        self.expected = args.renewals
        self.confirmed = 0
        self.last = 0
        self.next_sample = 0
        self.prompt = None
        self.log("first_frame", seconds=0)
        self.sample()
        if check_input:
            self.input(False)

    def elapsed(self):
        return time.monotonic() - self.start

    def log(self, event, **data):
        data.setdefault("seconds", round(self.elapsed(), 2))
        report(event, round=self.number, host_index=self.index, **data)

    def sample(self):
        last_sample = self.duration - int(self.expire)
        if self.next_sample <= min(self.elapsed(), last_sample):
            extra = {}
            if self.launchers:
                self.check_status()
                extra["launchers"] = [resources(pid) for pid in self.launchers]
            self.log("connected", host=resources(self.host_pid), viewer=resources(self.viewer_pid),
                     **extra)
            self.next_sample += 60

    def input(self, blocked):
        self.check_input(blocked)
        self.log("input_paused" if blocked else "input_received")

    def offer(self):
        self.file.offer()
        self.offered = True
        self.log("file_pending")
        self.input(True)

    def tick(self):
        self.sample()
        if (self.file and not self.offered and self.overlap != "offer-during"
                and self.elapsed() >= self.interval - 55):
            self.offer()
            assert not window_for_pid(self.host_pid, "远程协助 · 继续共享")
        if (self.file and self.expire and self.prompt is not None and not self.late_check
                and self.elapsed() - self.prompt >= GRACE_SECONDS - 30):
            self.file.verify()
            assert window_for_pid(self.host_pid, "远程协助 · 继续共享")
            self.log("both_pending")
            self.input(True)
            self.late_check = True
        if self.prompt is not None or self.elapsed() - self.last < self.interval - 20:
            return

        def dialog():
            return window_for_pid(self.host_pid, "远程协助 · 继续共享")

        window = dialog()
        if not window:
            if self.elapsed() - self.last > self.interval + 30:
                raise RuntimeError("Missing continue prompt")
            return
        self.prompt = self.elapsed()
        self.log("prompt")
        if self.check_input:
            self.input(True)
        if self.file:
            # The reminder can precede the first-frame minute boundary.
            # Sample before the synchronous GTK offer/withdraw operations.
            time.sleep(max(0, self.interval - self.elapsed()))
            self.sample()
            if not self.offered:
                self.offer()
            self.file.verify()
            assert dialog()
            self.log("overlap")
            if self.overlap == "withdraw-first":
                self.file.withdraw()
                assert dialog()
                self.log("file_withdrawn")
                self.input(True)
        if self.expire:
            return
        if self.confirmed >= self.expected:
            raise RuntimeError("Unexpected continue prompt")
        confirm(window, self.host_pid, self.binary, "继续共享", guard=self.guard)
        wait(lambda: not dialog(), "Continue prompt still showing")
        self.last = self.elapsed()
        self.confirmed += 1
        self.prompt = None
        self.log("continued")
        if self.file and self.overlap != "withdraw-first":
            self.file.verify()
            self.input(True)
            self.file.withdraw()
            self.log("file_withdrawn")
        if self.check_input:
            self.input(False)

    def hold(self, exited):
        while True:
            if exited():
                if (not self.expire or self.prompt is None
                        or self.elapsed() - self.prompt < GRACE_SECONDS - 20):
                    raise RuntimeError("Session exited prematurely")
                self.log("expired", host_state=process_state(self.host_pid),
                         viewer_state=process_state(self.viewer_pid))
                return
            if self.expire and self.elapsed() > self.duration + 40:
                raise RuntimeError("Session did not expire naturally")
            if not self.expire and self.elapsed() >= self.duration:
                break
            self.tick()
            time.sleep(.25 if self.elapsed() - self.last >= self.interval - 20 else 1)
        self.finish()

    def finish(self):
        self.sample()
        if self.elapsed() < self.duration or self.confirmed != self.expected or self.expire:
            raise RuntimeError("Duration or confirmation count mismatch")
        self.log("duration_reached")
