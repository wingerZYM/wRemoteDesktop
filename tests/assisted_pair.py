"""A single locally authorized Windows Host or Viewer. No remote command channel."""
import argparse
from contextlib import contextmanager
from dataclasses import dataclass
from datetime import datetime
import hashlib
from ipaddress import IPv4Network, IPv4Address
import json
import os
from pathlib import Path
import queue
import re
import subprocess
import sys
import threading
import time

from assisted import Refused, authorized, digest, require
from field_results import unique


ROLES = ("host", "viewer")
TASKS = {"windows-" + role: 300 for role in ROLES}
PROGRAMS = {"client": "wRemoteDesktop.exe"}
HELPERS = ("assisted.py", "assisted_pair.py", "assisted_pair_win.py", "assisted_windows.py",
           "field_results.py", "signaling_fixture.py", "verify_apps.py",
           "verify_support_windows.py", "verify_product_version.py")
STOP_AFTER = 15
HEX = r"[0-9a-f]{64}"


def bundle_digest():
    h = hashlib.sha256()
    for name in HELPERS:
        h.update((name + " " + digest(Path(__file__).with_name(name)) + "\n").encode())
    return h.hexdigest()


def private_address(text):
    address = IPv4Address(text)
    net = IPv4Network((address, 24), strict=False)
    require(str(address) == text and address not in (net.network_address, net.broadcast_address)
            and any(address in IPv4Network(block)
                    for block in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")), "private-ip")
    return net


def timestamp(text):
    value = datetime.fromisoformat(text)
    require(value.utcoffset() is not None, "timezone-required")
    return value.timestamp()


@dataclass(frozen=True)
class Plan:
    data: dict
    sha256: str
    window: tuple

    @classmethod
    def load(cls, path, expected):
        raw = path.read_bytes()
        require(len(raw) <= 4096 and hashlib.sha256(raw).hexdigest() == expected, "plan-mismatch")
        obj = json.loads(raw.decode("utf-8"), object_pairs_hook=unique)
        keys = {"task", "batch", "start", "end", "client", "helpers", "profile", *ROLES}
        require(isinstance(obj, dict) and obj.keys() == keys and obj["task"] == "windows-direct-159"
                and re.fullmatch("[0-9a-f]{32}", obj["batch"]), "invalid-plan")
        start, end = timestamp(obj["start"]), timestamp(obj["end"])
        require(0 < end - start <= 300, "invalid-window")
        for key in ("client", "helpers", "profile"):
            require(re.fullmatch(HEX, obj[key]), "invalid-digest")
        for role in ROLES:
            peer = obj[role]
            require(peer.keys() == {"identity", "ip"} and re.fullmatch(HEX, peer["identity"]),
                    "invalid-endpoint")
        a, b = obj["host"], obj["viewer"]
        require(a["identity"] != b["identity"] and a["ip"] != b["ip"]
                and private_address(a["ip"]) == private_address(b["ip"]), "invalid-pair")
        return cls(obj, expected, (start, end))

    def check_time(self):
        require(self.window[0] <= time.time() < self.window[1], "expired")

    def profile(self, path):
        raw = path.read_bytes()
        require(len(raw) <= 512 and hashlib.sha256(raw).hexdigest() == self.data["profile"],
                "profile-mismatch")
        # A single private address with a pinned leaf certificate. No fallback.
        version, host, port, pin = raw.decode("ascii").strip().split("|")
        require(version == "RDS1" and host == self.data["host"]["ip"]
                and re.fullmatch("[1-9][0-9]{0,4}", port) and int(port) <= 65535
                and re.fullmatch("[A-Za-z0-9_-]{43}", pin), "unexpected-service")
        return raw


def check_preferences(raw):
    require(len(raw) <= 16384, "invalid-settings")
    obj = json.loads(raw.decode("utf-8"), object_pairs_hook=unique)
    privacy = obj.get("privacy", {})
    require(type(obj.get("schemaVersion")) is int and obj["schemaVersion"] == 1
            and privacy.get("textClipboard") == "off" and privacy.get("fileTransfer") is False
            and obj.get("host", {}).get("adaptiveVideo", False) is False, "unsafe-settings")


def reserve(directory, batch, *, consume):
    # Retain the spent marker across cleanup, including failure and cancellation.
    path = directory / (batch + ".used")
    require(not os.path.lexists(path), "already-used")
    if consume:
        directory.mkdir(exist_ok=True)
        try:
            path.touch(exist_ok=False)
        except FileExistsError:
            raise Refused("already-used") from None


def check_inputs(plan, args, station):
    plan.check_time()
    require(plan.data["helpers"] == bundle_digest(), "wrong-helper")
    require(args.client.name == PROGRAMS["client"] and args.client.is_file()
            and not args.client.is_symlink() and digest(args.client) == plan.data["client"],
            "unexpected-client")
    raw = plan.profile(args.profile)
    station.check(plan.data[args.role])
    check_preferences(station.settings.read_bytes())
    reserve(station.ledger, plan.data["batch"], consume=False)
    plan.check_time()
    return raw


def direct_route(line):
    match = re.fullmatch(r"ICE_SELECTED policy=all local=(host|prflx|srflx) "
                         r"remote=(host|prflx|srflx) transport=(udp|tcp) candidate_protocol=\3", line)
    require(match, "unexpected-route")
    return match.group(3)


def painted(text):
    """Return counts from two consecutive complete intervals with new frames."""
    counts = []
    for line in text.split("\n")[:-1]:
        fields = line.split(" ")
        if fields[0] not in ("d2d", "halftone", "legacy"):
            continue
        require(len(fields) == 5 and all(re.fullmatch("[0-9]+", s) for s in fields[1:4]),
                "invalid-render-log")
        elapsed, decoded, draws = map(int, fields[1:4])
        if elapsed >= 1000000 and decoded and draws:
            require(len(fields[4].split(",")) == draws
                    and re.fullmatch("[0-9]+(,[0-9]+)*", fields[4]), "invalid-draw-count")
            counts.append(draws)
            if len(counts) == 2:
                return counts
        else:
            counts.clear()
    return []


class Child:
    def __init__(self, process, render_path):
        self.process = process
        self.render_path = render_path
        self.events = queue.SimpleQueue()
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        try:
            for raw in self.process.stdout:
                self.events.put(raw.decode("utf-8", "replace").rstrip("\r\n"))
        finally:
            self.events.put(None)

    def connect(self, code):
        self.process.stdin.write(code.encode("ascii") + b"\n")
        self.process.stdin.flush()

    def render(self):
        if not self.render_path.exists():
            return ""
        return self.render_path.read_text(encoding="ascii")

    def poll(self):
        lines = []
        try:
            for _ in range(128):
                item = self.events.get(timeout=0 if lines else .1)
                if item is None:
                    require(self.process.wait(timeout=3) == 0, "bad-exit")
                    return lines, True
                lines.append(item)
        except queue.Empty:
            pass
        return lines, False


@contextmanager
def child_session(run, role, profile, guard):
    render = profile.parent / "render.log"
    command = [run.paths["client"], "--desktop-session", "--role=" + role,
               "--signaling-config=" + str(profile)]
    if role == "viewer":
        command.append("--render-log=" + str(render))
    guard()
    process = subprocess.Popen(command, cwd=profile.parent, stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    child = None
    try:
        child = Child(process, render)
        yield child
    finally:
        # Pipe EOF is the same cancellation path used by the Windows launcher.
        # Kill only our child on timeout and never count forced exit as success.
        try:
            try:
                process.stdin.close()
            except BrokenPipeError:
                pass
            try:
                process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
                raise Refused("forced-cleanup") from None
        finally:
            if child is not None:
                child.reader.join(timeout=2)
            process.stdout.close()


class Session:
    """Consume child status in memory. Never copy raw stdout to a report."""
    def __init__(self, run, role, endpoint):
        self.run = run
        self.role = role
        self.endpoint = endpoint
        self.code = None
        self.transport = None
        self.sharing_since = None
        self.state = "starting"

    def advance(self, state, **data):
        self.state = self.run.step = state
        self.run.log(state, **data)

    def status(self, line):
        name, _, value = line.partition(" ")
        if name == "ICE_SELECTED":
            transport = direct_route(line)
            require(self.transport in (None, transport), "route-changed")
            self.transport = transport
            return
        if name in ("CONSENT_DECLINED", "CONSENT_TIMEOUT", "CONSENT_ERROR", "HOST_ERROR",
                    "NO_DESKTOP", "CODE_UNAVAILABLE", "LOCAL_DISCONNECT", "AUDIO_ON",
                    "PERMISSIONS_REQUIRED", "INVALID", "CONFIG_ERROR", "UNREACHABLE",
                    "CONNECTION_FAILED", "ADMISSION_DENIED", "PIN_MISMATCH", "CERT_INVALID"):
            raise Refused(name.lower())
        if self.role == "host":
            if name == "READY":
                require(self.state == "starting" and re.fullmatch("[0-9]{12}", value), "invalid-code")
                self.code = value
                self.endpoint.show_code(value)
                self.advance("code_shown")
            elif name == "CONNECTED":
                require(self.state == "prompt", "unobserved-consent")
                self.advance("connected")
            elif name == "DISCONNECTED":
                require(self.state == "stop_requested", "peer-disconnected")
            elif name == "REVOKED":
                require(self.state == "stop_requested", "unexpected-revocation")
                self.advance("revoked")
        else:
            if name == "CONSENT_REQUIRED":
                require(self.state == "code_entered", "unexpected-request")
                self.advance("waiting_for_consent")
            elif name == "CONSENT_ACCEPTED":
                require(self.state == "waiting_for_consent", "unexpected-approval")
                self.advance("consent_accepted")
            elif name == "CONNECTED":
                require(self.state == "consent_accepted", "unobserved-consent")
                self.advance("connected")
            elif name == "FIRST_FRAME":
                require(self.state == "connected" and re.fullmatch("[1-9][0-9]{0,4}x[1-9][0-9]{0,4}", value),
                        "invalid-first-frame")
                self.advance("first_frame", size=value)

    def tick(self):
        if self.role == "host":
            if self.state == "code_shown" and self.endpoint.prompt():
                self.endpoint.clear_code()
                self.advance("prompt")
            if self.state == "connected" and self.transport and self.endpoint.bar():
                self.sharing_since = time.monotonic()
                self.advance("sharing", transport=self.transport)
            if self.state == "sharing":
                require(self.endpoint.bar(), "lost-stop-control")
                if time.monotonic() - self.sharing_since >= STOP_AFTER:
                    self.run.check()
                    self.endpoint.stop_sharing()
                    self.advance("stop_requested")
        elif self.state == "first_frame":
            if self.transport and self.endpoint.visible():
                counts = painted(self.endpoint.render())
                if counts:
                    self.advance("painted", transport=self.transport, draws=counts)

    def finish(self):
        self.run.check()
        if self.role == "host":
            require(self.state == "revoked", "host-incomplete")
            require(self.endpoint.code_invalid(self.code), "code-not-revoked")
            self.advance("old_code_invalid")
        else:
            require(self.state == "painted", "viewer-incomplete")
            self.advance("disconnected")
        self.advance("reaped")


def execute(plan, args, station):
    require(args.role in ROLES and (args.check == args.role or args.authorize == args.role),
            "authorization-required")
    raw = check_inputs(plan, args, station)
    if args.check:
        print("Local prerequisites checked. No authorization consumed or session launched.")
        return
    require(args.authorize == args.role, "authorization-required")
    args.authorize = "windows-" + args.role
    args.client_sha256 = plan.data["client"]
    with authorized(args, TASKS, PROGRAMS, window=plan.window) as (run, root):
        profile = root / "signaling.conf"
        profile.write_bytes(raw)
        run.step = "local-check"
        target = plan.data[args.role]

        def guard():
            run.check()
            station.check(target)
            check_preferences(station.settings.read_bytes())
            require(digest(profile) == plan.data["profile"], "profile-changed")

        guard()
        station.confirm(args.role, plan, guard)
        guard()
        require(digest(args.plan) == plan.sha256 and bundle_digest() == plan.data["helpers"],
                "authorization-changed")
        reserve(station.ledger, plan.data["batch"], consume=True)
        run.log("bound", plan=plan.sha256, batch=plan.data["batch"], role=args.role)
        code = None
        if args.role == "viewer":
            run.step = "enter-code"
            code = station.read_code(guard)
            require(re.fullmatch("[0-9]{12}", code), "invalid-code")
        guard()
        require(digest(run.paths["client"]) == args.client_sha256, "binary-changed")
        with station.launch(run, args.role, profile, guard) as endpoint:
            session = Session(run, args.role, endpoint)
            if code:
                guard()
                endpoint.connect(code)
                session.advance("code_entered")
            while True:
                guard()
                lines, exited = endpoint.poll()
                guard()
                for line in lines:
                    session.status(line)
                if exited:
                    session.finish()
                    break
                session.tick()
        guard()


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", choices=ROLES, help="Read-only local prerequisites")
    mode.add_argument("--authorize", choices=ROLES, help="One local role, with console confirmation")
    mode.add_argument("--identity", action="store_true", help="Print only local binding and bundle hashes")
    parser.add_argument("--plan", type=Path)
    parser.add_argument("--plan-sha256")
    parser.add_argument("--client", type=Path)
    parser.add_argument("--profile", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if not args.identity and (not all((args.plan, args.plan_sha256, args.client, args.profile))
                              or bool(args.output) != bool(args.authorize)):
        parser.error("Supply plan, plan-sha256, client and profile. Output is required only for --authorize.")
    require(sys.platform == "win32" and __debug__, "requires-windows")
    from assisted_pair_win import Station

    station = Station()
    if args.identity:
        print(json.dumps(dict(identity=station.identity(), helpers=bundle_digest())))
        return
    args.role = args.check or args.authorize
    execute(Plan.load(args.plan, args.plan_sha256), args, station)


if __name__ == "__main__":
    try:
        main()
    except (Exception, KeyboardInterrupt) as exc:
        sys.exit("Assisted test stopped: " + (str(exc) if isinstance(exc, Refused) else type(exc).__name__))
