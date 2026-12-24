"""Offline only. No desktop connection, real support code or signaling service."""
from contextlib import contextmanager, redirect_stderr, redirect_stdout
from copy import deepcopy
from datetime import datetime, timedelta, timezone
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from assisted import Refused, digest
from assisted_pair import (Plan, bundle_digest, child_session, direct_route, execute, painted)
from field_results import records
from verify_assisted_pair import verify


CODE = "000000000001"
ICE = "ICE_SELECTED policy=all local=host remote=host transport=udp candidate_protocol=udp"
PAINT = "d2d 1001000 4 2 191,300\n"
HOST = [(0, ["READY " + CODE]), (3, ["CONNECTING"]), (7, [ICE, "CONNECTED"]),
        (22, []), (23, ["DISCONNECTED", "REVOKED"])]
VIEWER = [(3, ["REQUESTING", "CONSENT_REQUIRED"]), (6, ["CONSENT_ACCEPTED"]),
          (7, [ICE, "CONNECTED"]), (8, ["FIRST_FRAME 1280x720"]), (11, []), (23, [])]


class Fixture:
    def __init__(self, root, role):
        self.role = role
        self.ledger = root / ("spent-" + role)
        self.settings = root / "settings.json"
        self.settings.write_text(json.dumps(dict(schemaVersion=1, privacy=dict(
            textClipboard="off", fileTransfer=False))))
        self.target = dict(ip="192.168.77.11" if role == "host" else "192.168.77.12",
                           identity=("a" if role == "host" else "b") * 64)
        self.script = list(HOST if role == "host" else VIEWER)
        self.actions = []
        self.now = 0
        self.mutate = None

    def check(self, target):
        if target != self.target:
            raise Refused("wrong-station")

    def confirm(self, role, plan, guard):
        guard()
        self.actions.append("authorize-" + role)

    def read_code(self, guard):
        self.now = 1
        return CODE

    @contextmanager
    def launch(self, run, role, profile, guard):
        self.actions.append("launch-" + role)
        self.root = profile.parent
        self.run = run
        try:
            yield self
        finally:
            self.actions.append("closed")

    def poll(self):
        self.now, lines = self.script.pop(0)
        if self.mutate:
            self.mutate(self)
        return lines, not self.script

    def show_code(self, code):
        self.actions.append("show-code")

    def clear_code(self):
        self.actions.append("clear-code")

    def connect(self, code):
        self.actions.append("connect")

    def prompt(self):
        return self.now >= 3

    def bar(self):
        return True

    def stop_sharing(self):
        self.actions.append("stop")

    def code_invalid(self, code):
        return code == CODE

    def visible(self):
        return True

    def render(self):
        return PAINT * (2 if self.now >= 10 else 1)


class PairTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.enterContext(redirect_stderr(io.StringIO()))
        self.enterContext(redirect_stdout(io.StringIO()))
        self.root = root = Path(temp.name)
        self.client = root / "wRemoteDesktop.exe"
        self.client.write_bytes(b"non-executable input")
        self.profile = root / "signaling.conf"
        self.profile.write_bytes(b"RDS1|192.168.77.11|45873|" + b"P"*43)
        self.host = Fixture(root, "host")
        self.viewer = Fixture(root, "viewer")
        now = datetime.now(timezone.utc)
        self.data = dict(task="windows-direct-159", batch="e"*32,
                         start=(now - timedelta(seconds=2)).isoformat(),
                         end=(now + timedelta(seconds=270)).isoformat(),
                         client=digest(self.client), profile=digest(self.profile),
                         helpers=bundle_digest(), host=self.host.target, viewer=self.viewer.target)
        self.path = root / "plan.json"
        self.plan = self.load_plan()

    def load_plan(self, **fields):
        self.path.write_text(json.dumps(self.data | fields))
        return Plan.load(self.path, digest(self.path))

    def invoke(self, station, *, check=False, plan=None):
        path = self.root / (station.role + str(len(station.actions)) + ".jsonl")
        args = SimpleNamespace(client=self.client, profile=self.profile, role=station.role,
                               output=path, plan=self.path, check=station.role if check else None,
                               authorize=None if check else station.role)
        with patch("time.monotonic", side_effect=lambda: station.now):
            execute(plan or self.plan, args, station)
        if check:
            self.assertFalse(path.exists())
            return
        self.assertNotIn(CODE, path.read_text())
        self.assertNotIn("192.168", path.read_text())
        self.assertFalse(station.root.exists())
        return list(records(path))

    def test_two_roles_and_single_use(self):
        for station in self.host, self.viewer:
            self.invoke(station, check=True)
            self.assertFalse(station.ledger.exists())
            self.assertEqual(station.actions, [])
        result = verify(self.plan, self.invoke(self.host), self.invoke(self.viewer))
        self.assertEqual(result["transport"], "udp")
        self.assertEqual(result["consent_wait_ms"], 3000)
        self.assertEqual(self.host.actions, ["authorize-host", "launch-host", "show-code",
                                             "clear-code", "stop", "closed"])
        self.assertEqual(self.viewer.actions, ["authorize-viewer", "launch-viewer", "connect", "closed"])
        with self.assertRaisesRegex(Refused, "already-used"):
            self.invoke(self.host)

    def test_scope_is_fixed_and_digest_bound(self):
        for change in (dict(task="any"), dict(add_command="no"), dict(batch="invalid"),
                       dict(viewer=self.data["host"]), dict(start="2000-01-01T00:00:00Z"),
                       dict(host=self.data["host"] | {"ip": "127.0.0.1"}),
                       dict(viewer=self.data["viewer"] | {"ip": "192.168.78.12"})):
            with self.subTest(change=change), self.assertRaises(Refused):
                self.load_plan(**change)
        with self.assertRaisesRegex(Refused, "plan-mismatch"):
            Plan.load(self.path, self.plan.sha256)
        self.path.write_text('{"host":1,"host":2}')
        with self.assertRaises(ValueError):
            Plan.load(self.path, digest(self.path))

    def test_wrong_role_expiry_and_substitution_refuse_before_launch(self):
        for plan in (self.load_plan(client="0"*64), self.load_plan(helpers="0"*64),
                     self.load_plan(profile="0"*64),
                     self.load_plan(host=self.data["viewer"], viewer=self.data["host"]),
                     self.load_plan(start="2020-01-01T00:00:00Z", end="2020-01-01T00:04:00Z")):
            with self.assertRaises(Refused):
                self.invoke(self.host, plan=plan)
        self.assertEqual(self.host.actions, [])

    def test_refuses_fallback_profiles_and_unsafe_preferences(self):
        for address in ("192.168.77.12", "192.168.77.11,8.8.8.8", "localhost"):
            self.profile.write_text("RDS1|" + address + "|45873|" + "P"*43)
            with self.assertRaisesRegex(Refused, "unexpected-service"):
                self.invoke(self.host, plan=self.load_plan(profile=digest(self.profile)))
        self.profile.write_text("RDS1|192.168.77.11|45873|" + "P"*43)
        self.host.settings.write_text('{"schemaVersion":1}')
        with self.assertRaisesRegex(Refused, "unsafe-settings"):
            self.invoke(self.host)
        self.assertEqual(self.host.actions, [])

    def failed_run(self, station, reason):
        with self.assertRaisesRegex(Refused, reason):
            self.invoke(station)
        rows = list(records(self.root / (station.role + "0.jsonl")))
        self.assertEqual(rows[-1]["event"], "stopped")
        self.assertTrue(rows[-1]["cleaned"])
        self.assertFalse(station.root.exists())
        self.assertEqual(station.actions[-1], "closed")
        self.assertNotIn("stop", station.actions)
        self.assertIn("stopped", str(rows))
        return rows

    def test_mid_session_stop_is_final(self):
        self.host.mutate = lambda s: s.run.stop.touch()
        self.failed_run(self.host, "local-stop")
        with self.assertRaisesRegex(Refused, "already-used"):
            self.invoke(self.host)

    def test_changed_target_and_elapsed_deadline(self):
        self.host.mutate = lambda s: setattr(s, "target", {})
        self.failed_run(self.host, "wrong-station")
        self.viewer.script.insert(0, (301, []))
        self.failed_run(self.viewer, "expired")

    def test_plan_changed_during_confirmation(self):
        self.host.confirm = lambda *args: self.path.write_text("{}")
        with self.assertRaisesRegex(Refused, "authorization-changed"):
            self.invoke(self.host)
        self.assertFalse(self.host.ledger.exists())
        self.assertEqual(self.host.actions, [])
        with self.assertRaises(FileExistsError):
            self.invoke(self.host)

    def test_settings_or_staged_profile_changed(self):
        self.host.mutate = lambda s: s.settings.write_text("{}")
        self.failed_run(self.host, "unsafe-settings")
        self.assertNotIn("show-code", self.host.actions)
        self.viewer = Fixture(self.root, "viewer")
        self.viewer.mutate = lambda s: (s.root / "signaling.conf").write_text("changed")
        self.failed_run(self.viewer, "profile-changed")

    def test_lost_stop_bar_and_changed_ice(self):
        self.host.bar = lambda: self.host.now < 22
        self.failed_run(self.host, "lost-stop-control")
        self.viewer.script[4] = (11, [ICE.replace("udp", "tcp")])
        self.failed_run(self.viewer, "route-changed")

    def test_manual_stop_is_not_counted_as_the_planned_stop(self):
        self.host.script[3] = (12, ["DISCONNECTED"])
        self.failed_run(self.host, "peer-disconnected")
        self.viewer.script[4] = (11, ["LOCAL_DISCONNECT"])
        self.failed_run(self.viewer, "local_disconnect")

    def test_no_revocation_or_old_code_still_valid(self):
        self.host.script[-1] = (23, ["DISCONNECTED"])
        with self.assertRaisesRegex(Refused, "host-incomplete"):
            self.invoke(self.host)

    def test_reused_code_blocks_pass(self):
        self.host.code_invalid = lambda _: False
        with self.assertRaisesRegex(Refused, "code-not-revoked"):
            self.invoke(self.host)

    def test_consent_and_peer_failure_do_not_retry(self):
        self.host.script[2] = (6, ["DISCONNECTED"])
        self.failed_run(self.host, "peer-disconnected")
        self.viewer.script[1] = (6, ["CONSENT_DECLINED"])
        self.failed_run(self.viewer, "consent_declined")

    def test_no_prompt_or_missing_paint_fails(self):
        self.host.prompt = lambda: False
        self.failed_run(self.host, "unobserved-consent")
        self.viewer.render = lambda: PAINT
        self.failed_run(self.viewer, "viewer-incomplete")

    def test_no_raw_failure_evidence_and_no_relay(self):
        self.host.script[2] = (7, [ICE.replace("local=host", "local=relay")])
        rows = self.failed_run(self.host, "unexpected-route")
        self.assertNotIn(CODE, str(rows))
        for line in ("ICE_SELECTED", ICE.replace("policy=all", "policy=relay"),
                     ICE.replace("remote=host", "remote=relay")):
            with self.assertRaises(Refused):
                direct_route(line)
        self.assertFalse(painted(PAINT + "d2d 1000010 0 0 \n" + PAINT))
        self.assertFalse(painted(PAINT + PAINT.rstrip()))
        with self.assertRaisesRegex(Refused, "invalid-draw-count"):
            painted(PAINT + "d2d 1000010 2 2 191\n")

    def test_review_rejects_incomplete_mixed_and_out_of_window(self):
        host, viewer = self.invoke(self.host), self.invoke(self.viewer)
        for role in (host, viewer):
            for index in range(len(role)):
                with self.assertRaises(Refused):
                    cut = role[:index] + role[index + 1:]
                    verify(self.plan, cut if role is host else host, cut if role is viewer else viewer)
        for index, change in ((0, dict(programs={})), (1, dict(batch="d"*32)), (1, dict(role="host")),
                              (1, dict(plan="1"*64)), (2, dict(source="field")), (2, dict(task="files")),
                              (3, dict(secret="redacted")), (-4, dict(transport="tcp")),
                              (-4, dict(draws=[2, 0])),
                              (-1, dict(cleaned=False)), (-1, dict(elapsed_ms=291000))):
            rows = deepcopy(viewer)
            rows[index].update(change)
            with self.subTest(change=change), self.assertRaises(Refused):
                verify(self.plan, host, rows)
        with self.assertRaisesRegex(Refused, "incompatible-timelines"):
            for row in viewer:
                row["elapsed_ms"] += 50000 if row["event"] not in ("prepared", "bound") else 0
            verify(self.plan, host, viewer)

    def test_valid_reports_from_different_plans_cannot_be_paired(self):
        h = self.invoke(self.host)
        other = self.load_plan(batch="d"*32)
        v = self.invoke(self.viewer, plan=other)
        for plan in self.plan, other:
            with self.assertRaisesRegex(Refused, "wrong-authorization"):
                verify(plan, h, v)


class PipeTest(unittest.TestCase):
    def test_real_child_receives_only_code_and_eof_on_abort(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            exe = Path("wRemoteDesktop.exe")
            popen = subprocess.Popen

            def fixture(command, **options):
                self.assertEqual(command[:3], [exe, "--desktop-session", "--role=viewer"])
                self.assertNotIn(CODE, str(command))
                program = ("import sys; data=sys.stdin.buffer.readline(); "
                           "print('OK' if data==b'" + CODE + r"\n' else 'BAD',flush=True); "
                           "sys.exit(0 if not sys.stdin.buffer.read() else 2)")
                return popen([sys.executable, "-I", "-c", program], **options)

            with patch("assisted_pair.subprocess.Popen", side_effect=fixture), self.assertRaises(Refused):
                with child_session(SimpleNamespace(paths={"client": exe}), "viewer",
                                   root / "signaling.conf", lambda: None) as child:
                    child.connect(CODE)
                    self.assertEqual(child.events.get(timeout=5), "OK")
                    raise Refused("local-stop")
            self.assertEqual(child.process.returncode, 0)
            self.assertFalse(child.reader.is_alive())
