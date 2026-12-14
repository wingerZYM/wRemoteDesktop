"""Offline fixed-policy replay checks. No browser, driver or network required."""
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

import replay_video as video


def sample(second, **extra):
    values = dict(schema=1, elapsed_ms=second * 1000, route_epoch=1, encoder_epoch=1,
                  streams=1, sample_ms=1000, encoded_bytes=600000, encoded_frames=30,
                  key_frames=0, primary_bytes=500000, retry_bytes=0, nack_delta=0,
                  pli_delta=0, limit_bps=5500000, limit_ok=1, sender_limit_bps=5500000,
                  sender_ok=1, sender_count=1, sender_failures=0, encoder_codec="AV1",
                  encoder_backend="libaom", encoder_request_bps=5200000)
    values.update(extra)
    return values


class ReplayTest(unittest.TestCase):
    def test_recovery_inputs(self):
        rows = [sample(1, available_bps=3300000, moving=1, encoder_moving=0,
                       capture_moving=1, device_reason="low-rate"), sample(2, moving=1),
                sample(3, streams=2, available_bps=6600000, capture_moving=1)]
        with mock.patch.object(video.subprocess, "run") as run:
            run.return_value.stdout = "".join(
                f'{r["elapsed_ms"]} stable 3300000\n' for r in rows)
            list(video.decisions(rows, "controller", 5500000))
        inputs = run.call_args.kwargs["input"].splitlines()
        self.assertEqual([line.split()[4] for line in inputs[:2]], ["0", "1"])
        self.assertEqual([line.split()[-4:] for line in inputs],
                         [["600000", "3300000", "1", "1"], ["600000", "-1", "0", "0"],
                          ["600000", "-1", "0", "0"]])

    def test_fixed_trace(self):
        trace = [sample(0), sample(1), sample(2, key_frames=1),
                 sample(3, retry_bytes=125000, nack_delta=4),
                 sample(4, retry_bytes=125000, nack_delta=8),
                 sample(5, pair_rtt_ms=350), sample(6, available_bps=300000),
                 sample(7, available_bps=5000000),
                 sample(8, primary_bytes=0, encoded_bytes=0, encoded_frames=0)]
        output = list(video.replay(trace))
        self.assertEqual(output, list(video.replay(trace)))
        self.assertNotIn("primary_bps", output[0])
        self.assertEqual(output[1]["primary_bps"], 4000000)
        self.assertEqual(output[1]["encoded_bps"], 4800000)
        self.assertEqual(output[3]["retry_pct"], "20.000")
        self.assertEqual(output[5]["retry_bps"], 0)
        self.assertNotIn("available_bps", output[5])
        self.assertEqual(output[8]["state"], "idle")
        self.assertNotIn("retry_pct", output[8])
        for row in output[1:]:
            video.validate_limit(row, 5500000)

    def test_boundaries(self):
        missing = sample(2)
        del missing["retry_bytes"]
        trace = [sample(0), sample(1), sample(0), missing, sample(3, route_epoch=2),
                 sample(4, route_epoch=2, encoder_epoch=2, width=1280),
                 sample(8), sample(9), sample(10, streams=2)]
        self.assertEqual([row["state"] for row in video.replay(trace)],
                         ["baseline", "active", "baseline", "baseline",
                          "baseline", "baseline", "active", "baseline"])
        for changes in ({"sender_failures": 1}, {"limit_ok": 0},
                        {"encoder_request_bps": 5501000}):
            with self.assertRaises(ValueError):
                video.validate_limit(sample(1, **changes), 5500000)

    def test_sources(self):
        data = sample(1, elapsed_ms="1000", token="private",
                      device_reason="paint", painted_frames=15, visible=1)
        line = json.dumps(data).encode() + b"\n"
        log = io.BytesIO(b"DIAG {}\n123.0 VIDEO_SAMPLE " + line)
        rows = list(video.parse(log))
        self.assertNotIn("private", str(rows))
        self.assertEqual(rows[0]["device_reason"], "paint")
        self.assertEqual(rows[0]["painted_frames"], 15)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "test.zip"
            with zipfile.ZipFile(path, "w") as archive:
                archive.writestr("video_samples.jsonl", line)
            self.assertEqual(rows, list(video.records(path)))
        for invalid in (sample(1, schema=2), sample(1, elapsed_ms=-1),
                        sample(1, device_reason="private"), sample(1, visible="ip"),
                        sample(1, encoder_path="private")):
            with self.assertRaises(ValueError):
                list(video.parse([json.dumps(invalid).encode()]))


if __name__ == "__main__":
    unittest.main()
