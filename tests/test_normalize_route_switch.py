import json
from pathlib import Path
import tempfile
import unittest

from field_results import check_fields, digest
from normalize_route_switch import endpoints, normalize
import playback_evidence
from test_field_results import FieldFixture
from test_route_switch import timeline
from verify_route_switch import verify


def split_logs(rows, folder, source="synthetic", error=0, **extra):
    """Encode a normalized fixture as two independent timestamped status logs."""
    files = []
    for role, offset in (("host", -20), ("viewer", -100)):
        path = folder / (role + ".log")
        files.append(path)
        scale = 1000 if role == "host" else 1
        with path.open("w", encoding="utf-8") as out:
            print(json.dumps(dict(session=1, role=role, run="run-A", source=source,
                                  connection=1 if role == "host" else 2,
                                  unit="us" if scale == 1000 else "ms",
                                  offset_ms=offset, error_ms=error, **extra)), file=out)
            for row in rows:
                if row["role"] != role:
                    continue
                if row["session"] != 1 or row["connection"] != (1 if role == "host" else 2):
                    print((row["at_ms"] - offset) * scale, "DISCONNECTED", file=out)
                event = row["event"]
                if event == "ICE_SELECTED":
                    data = " ".join(f"{k}={row[k]}" for k in ("local", "remote", "transport"))
                    data += " private=discard-me"
                else:
                    payload = {k: v for k, v in row.items()
                               if k not in ("role", "event", "session", "connection", "at_ms")}
                    data = json.dumps(dict(payload, private="discard-me"))
                print((row["at_ms"] - offset) * scale, event, data, file=out)
    return files


class NormalizeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)

    def test_two_directions_and_allowlist(self):
        for reverse in (False, True):
            original = timeline(reverse)
            rows, summary = normalize(*split_logs(original, self.folder))
            self.assertEqual(summary, verify(original))
            self.assertEqual(summary, verify(rows))
            self.assertNotIn("discard-me", json.dumps(rows))
            self.assertEqual([r["at_ms"] for r in rows], [r["at_ms"] for r in original])

    def test_unknown_clock_or_wrong_session(self):
        for field, value in (("error_ms", None), ("offset_ms", 0.1), ("unit", "s"),
                             ("source", "field"), ("session", 2), ("role", "host")):
            host, viewer = split_logs(timeline(), self.folder)
            lines = viewer.read_text().splitlines()
            lines[0] = json.dumps(dict(json.loads(lines[0]), **{field: value}))
            viewer.write_text("\n".join(lines))
            with self.subTest(field=field), self.assertRaises(ValueError):
                normalize(host, viewer)

    def test_clock_bound_counts_at_both_ends(self):
        rows = timeline()
        with self.assertRaises(ValueError):
            normalize(*split_logs(rows, self.folder, error=1))
        for diag in (rows[3], rows[7]):
            diag["at_ms"] += 20
        logs = split_logs(rows, self.folder, error=10)
        result, _ = normalize(*logs)
        result[-1]["error_ms"] += 1
        with self.assertRaises(ValueError):
            verify(result)
        rows[2]["at_ms"] = 30
        with self.assertRaises(ValueError):
            normalize(*split_logs(rows, self.folder, error=10))

    def test_reject_missing_or_corrupt_evidence(self):
        for index in range(8):
            rows = timeline()
            del rows[index]
            with self.subTest(index=index), self.assertRaises(ValueError):
                normalize(*split_logs(rows, self.folder))
        rows = timeline()
        rows[4]["connection"] = 3
        with self.assertRaises(ValueError):
            normalize(*split_logs(rows, self.folder))
        rows = timeline()
        rows[2]["adaptive_write"] = 1
        with self.assertRaises(ValueError):
            normalize(*split_logs(rows, self.folder))
        for line in ("20000 DISCONNECTED", "20000 VIDEO_SENDER_LIMIT ok=0",
                     "9 ICE_SELECTED local=host", "20000 DIAG discard-me"):
            host, viewer = split_logs(timeline(), self.folder)
            with viewer.open("a") as stream:
                print(line, file=stream)
            with self.assertRaises(ValueError) as caught:
                normalize(host, viewer)
            self.assertNotIn("discard-me", str(caught.exception))

    def test_playback_preserves_first_frame_and_zero_paint(self):
        rows = timeline()
        early = dict(rows[7], at_ms=12000, paint_fps="0")
        logs = split_logs(rows[:7] + [early, rows[7]], self.folder)
        lines = logs[1].read_text().splitlines()
        lines.insert(2, "200 FIRST_FRAME")
        logs[1].write_text("\n".join(lines))
        with self.assertRaisesRegex(ValueError, "playback"):
            normalize(*logs)
        events = endpoints(*logs)
        evidence = playback_evidence.timeline(events)
        self.assertEqual(evidence["first"], 100)
        self.assertEqual(evidence["phases"][1]["paints"][0], [12000, False])
        for field, bad in (("sender_ok", 0), ("limit_bps", 0), ("connection", 9)):
            altered = [dict(r, **{field: bad}) if r["event"] == "VIDEO_SAMPLE" and
                       r["route_epoch"] == 2 else r for r in events]
            with self.assertRaises(ValueError):
                playback_evidence.timeline(altered)

    def test_candidate_resolution_requires_live_generation(self):
        rows = timeline()
        rows[0]["remote"] = "prflx"
        logs = split_logs(rows, self.folder)
        lines = logs[1].read_text().splitlines()
        lines[2:2] = ["200 FIRST_FRAME", "300 ICE_RESOLVED generation=1 remote=srflx"]
        logs[1].write_text("\n".join(lines))
        events = endpoints(*logs)
        self.assertEqual(len(playback_evidence.timeline(events)["phases"]), 2)
        next(r for r in events if r["event"] == "ICE_RESOLVED")["generation"] = 2
        with self.assertRaisesRegex(ValueError, "stale"):
            playback_evidence.timeline(events)

    def test_early_paint_is_not_evidence(self):
        rows = timeline()
        early = dict(rows[7], at_ms=12000)
        result, _ = normalize(*split_logs(rows[:7] + [early, rows[7]], self.folder))
        self.assertEqual(len(result), 8)
        with self.assertRaises(ValueError):
            normalize(*split_logs(rows[:7] + [early], self.folder))


class FieldLinkTest(FieldFixture, unittest.TestCase):
    def test_switch_roles_share_one_interop_proof(self):
        self.plan["switch_cases"] = ["159-01"]
        self.pin_plan()
        attempt = self.attempt()
        host, viewer = split_logs(timeline(), self.root, "field", interop=self.interop(attempt))
        rows, _ = normalize(host, viewer)
        lines = viewer.read_text().splitlines()
        header = json.loads(lines[0])
        header["interop"]["signaling_group"] = "env-B"
        viewer.write_text("\n".join([json.dumps(header), *lines[1:]]))
        with self.assertRaisesRegex(ValueError, "inconsistent endpoint"):
            normalize(host, viewer)
        path = self.proofs / attempt["evidence"]
        path.write_text("".join(json.dumps(row) + "\n" for row in rows))
        catalog = self.audit(dict(attempt, evidence_sha256=digest(path)))
        self.assertEqual(catalog.calls[0]["signaling_group"], "env-A")
        rows[-1]["interop"] = header["interop"]
        path.write_text("".join(json.dumps(row) + "\n" for row in rows))
        with self.assertRaisesRegex(ValueError, "inconsistent switch"):
            self.audit(dict(attempt, evidence_sha256=digest(path)))

    def test_switch_proof_must_match_field_source_and_run(self):
        self.plan["switch_cases"] = ["159-01"]
        self.pin_plan()
        attempt = self.attempt()
        path = self.proofs / attempt["evidence"]
        for source in ("synthetic", "field"):
            rows, _ = normalize(*split_logs(timeline(), self.root, source))
            path.write_text("".join(json.dumps(row) + "\n" for row in rows))
            attempt["evidence_sha256"] = digest(path)
            if source == "synthetic":
                with self.assertRaises(ValueError):
                    self.audit(attempt)
            else:
                self.assertEqual(self.audit(attempt).checks["159-01"][0].status, "passed")
                with self.assertRaises(ValueError):
                    self.audit(dict(attempt, id="run-B"))
