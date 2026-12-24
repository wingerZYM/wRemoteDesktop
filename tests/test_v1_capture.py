"""Test the V1 probe data format without GUI, network or policy emulation."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

import v1_capture as capture
import v1_viewer_win as viewer


class CaptureTest(unittest.TestCase):
    def test_marker(self):
        # Card 0x1234 with sync A and check nibble 4.
        top = [230 if bit == "1" else 30 for bit in f"{0xA12344:024b}"]
        bottom = [260 - x for x in top]
        self.assertEqual(viewer.decode(top, bottom), 0x1234)
        self.assertIsNone(viewer.decode(top[:-1], bottom))
        self.assertIsNone(viewer.decode(top, top))
        for i in range(24):
            top[i], bottom[i] = bottom[i], top[i]
            self.assertIsNone(viewer.decode(top, bottom))
            top[i], bottom[i] = bottom[i], top[i]

    def test_client_area_excludes_window_chrome(self):
        small = dict(left=1920, top=0, width=1904, height=973)
        self.assertFalse(viewer.fits(small, 3840, 2160))
        self.assertTrue(viewer.fits(small, 1600, 900, 2050, 40))
        self.assertFalse(viewer.fits(small, 1600, 900, 2240, 40))
        exact = dict(left=-3840, top=0, width=3840, height=2160)
        self.assertTrue(viewer.fits(exact, 3840, 2160, -3840, 0))
        self.assertFalse(viewer.fits(exact, 3840, 2160, -3840, 1))

    def test_caption_scan_stays_above_the_client(self):
        for left, top, border, caption, menu in (
            (-3840, -48, 8, 23, 19), (12, 12, 20, 58, 48)
        ):
            client = top + border + caption + menu
            box = (left, top, left + 1600, top + 980)
            points = list(viewer.caption_points(box, client))
            self.assertTrue(all(left < x < box[2] and top < y < client for x, y in points))
            self.assertTrue(any(border < y - top < border + caption for x, y in points))
        self.assertFalse(list(viewer.caption_points(box, top)))

    def test_three_clocks(self):
        ticks = iter([100, 120, 180, 200])
        p = capture.probe(
            lambda cmd: [110 if cmd == "clock" else 190],
            lambda cmd: [2130, 2170],
            lambda: next(ticks),
        )
        slow = p.copy()
        slow[3] += 5
        groups = [[slow, p], [[v + 1000000 for v in p]]]
        clock, relay = capture.clocks(groups, 10)
        self.assertEqual(clock[0], [100, 2130, 2170, 180])
        self.assertEqual(capture.relay_times(relay, [250000], (100, 10))[0], [249990])
        with self.assertRaises(ValueError):
            capture.relay_times(relay, [12], (100, 10))
        with self.assertRaises(ValueError):
            capture.relay_times(relay, [250000], (5, 10))
        p[3] = 109
        with self.assertRaises(ValueError):
            capture.clocks(groups, 10)

    def test_join_keeps_real_transition_and_repeated_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)

            def write(name, rows):
                (d / (name + ".jsonl")).write_text("".join(json.dumps(x) + "\n" for x in rows))

            trial = dict(begin=1000000, end=1200000, mode="off", binaries=["a" * 64, "b" * 64])
            (d / "trial.json").write_text(json.dumps(trial))
            (d / "limits.csv").write_text("950,20000\n1111,3000\n")
            base = [100, 10110, 10110, 120, 90, 110, 110, 130]
            write("clock", [[base], [[v + 3000000 for v in base]]])
            ice = ["event", 1, "ICE_SELECTED local=relay remote=relay transport=tcp"]
            sample = dict(
                schema=1,
                route_epoch=1,
                encoder_epoch=1,
                streams=1,
                width=3840,
                height=2160,
                encoder_codec="H264",
                encoder_path="vea",
                encoder_backend="hardware",
                limit_bps=5500000,
                sender_limit_bps=5500000,
                sender_count=1,
                sender_failures=0,
                sender_ok=1,
                limit_ok=1,
            )
            write(
                "host",
                [ice, ["source", 900000, 1], ["source", 1000000, 2]]
                + [
                    ["event", ms * 1000, "VIDEO_SAMPLE " + json.dumps(dict(sample, elapsed_ms=ms))]
                    for ms in [1000, 2000]
                ],
            )
            diag = dict(decoder_codec="H264", decoder_backend="D3D11", renderer="D3D11")
            write(
                "viewer",
                [
                    ice,
                    ["window", 3840, 2160, True],
                    ["event", 2, "FIRST_FRAME 3840x2160"],
                    ["event", 3, "DIAG " + json.dumps(diag)],
                ]
                + [["tick", 1035000 + i * 50000, f] for i, f in enumerate([1, 1, 2, 2])],
            )
            samples, trace, timeline, summary = capture.read(d, (5000, 200))
            capture.require_4k(samples, summary)
            self.assertEqual(timeline["samples_sha256"], hashlib.sha256(trace).hexdigest())
            self.assertEqual(timeline["limits"], [[1000000, 20000], [1111000, 3000]])
            self.assertEqual((summary["screen_samples"], summary["distinct_frames"]), (4, 2))

    def test_missing_route_or_lost_foreground(self):
        good = "ICE_SELECTED local=relay remote=relay transport=tcp"
        self.assertEqual(capture.route([good]), ["relay", "relay", "tcp"])
        for lines in ([], [good, good.replace("tcp", "udp")]):
            with self.assertRaises(ValueError):
                capture.route(lines)
        rows = [
            ["window", 3840, 2160, True],
            ["event", 1, "FIRST_FRAME 3840x2160"],
            [
                "event",
                2,
                'DIAG {"decoder_codec":"H264","decoder_backend":"D3D11","renderer":"D3D11"}',
            ],
        ]
        self.assertEqual(capture.viewer_path(rows)[1], "3840x2160")
        with self.assertRaises(ValueError):
            capture.viewer_path(rows + [["lost-foreground", 3]])
        with self.assertRaises(ValueError):
            capture.viewer_path(rows[:-1])

    def test_reject_resized_stream_even_if_desktop_was_4k(self):
        summary = dict(window=[3840, 2160], first_frame="3840x2160", fallback=False, mode="off")
        row = dict(
            width=3840,
            height=2160,
            encoder_backend="hardware",
            encoder_path="vea",
            encoder_codec="H264",
            limit_bps=5500000,
            sender_limit_bps=5500000,
            limit_ok=1,
            sender_ok=1,
            sender_count=1,
            sender_failures=0,
            elapsed_ms=1000,
        )
        capture.require_4k([row], summary)
        for change in (dict(width=1728, height=972), dict(sender_limit_bps=4320000)):
            with self.assertRaises(ValueError):
                capture.require_4k([row, dict(row, **change)], summary)
        for change in (dict(window=[1600, 900]), dict(first_frame="1728x972"), dict(fallback=True)):
            with self.assertRaises(ValueError):
                capture.require_4k([row], dict(summary, **change))


if __name__ == "__main__":
    unittest.main()
