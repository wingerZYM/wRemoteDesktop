import unittest

from verify_route_switch import verify


def timeline(reverse=False, relay=("udp", "tls"), receive_mbps=None, turn_kbps=12000):
    rows = []

    def add(at, role, event, **data):
        rows.append(dict(at_ms=at, session=1, connection=1 if role == "host" else 2,
                         role=role, event=event, **data))

    for i, relayed in enumerate((reverse, not reverse)):
        start = i * 10000
        route = "relay" if relayed else "direct"
        host, viewer = relay if relayed else ("udp", "udp")
        local = "relay" if relayed and host != "udp" else "host"
        remote = "relay" if relayed else "srflx"
        cap = (receive_mbps or 100) * 1000000
        if relayed:
            cap = min(cap, turn_kbps * 1000, 5500000 if relay != ("udp", "udp") else cap)
        add(start, "viewer", "ICE_SELECTED", local=remote, remote=local, transport=viewer)
        add(start + 10, "host", "ICE_SELECTED", local=local, remote=remote, transport=host)
        add(start + 1000, "host", "VIDEO_SAMPLE", schema=1, elapsed_ms=start + 950,
            route=route, transport=host, route_epoch=i + 1, encoder_epoch=1, streams=1,
            limit_bps=cap, limit_ok=1, sender_limit_bps=cap, sender_ok=1,
            sender_count=1, sender_failures=0)
        add(start + 6001, "viewer", "DIAG", route=route, transport=viewer,
            receive_fps="16.4", paint_fps="15.0")
    return rows


class RouteSwitchTest(unittest.TestCase):
    def test_viewer_only_tls(self):
        result = verify(timeline())
        self.assertEqual(result["before"]["limit_bps"], 100000000)
        self.assertEqual(result["after"]["limit_bps"], 5500000)
        self.assertEqual(result["after"]["route_epoch"], 2)

    def test_reverse_and_caps(self):
        for transport, receive, turn, expected in (
                (("udp", "udp"), None, 12000, 12000000),
                (("tcp", "udp"), None, 12000, 5500000),
                (("tcp", "tls"), 2, 12000, 2000000),
                (("tls", "tls"), 10, 1575, 1575000)):
            events = timeline(True, transport, receive, turn)
            result = verify(events, turn, receive)
            self.assertEqual(result["before"]["limit_bps"], expected)
            self.assertEqual(result["after"]["route"], "direct")

    def test_reconnect_or_incomplete(self):
        events = timeline()
        for index in range(len(events)):
            with self.subTest(missing=index), self.assertRaises(ValueError):
                verify(events[:index] + events[index+1:])
        with self.assertRaises(ValueError):
            verify(events[:4] + [dict(events[3], event="DISCONNECTED")] + events[4:])
        for key in ("session", "connection"):
            with self.subTest(changed=key), self.assertRaises(ValueError):
                verify(events[:4] + [dict(row, **{key: 3}) for row in events[4:]])

    def test_inconsistent_or_stale_evidence(self):
        for index, changes in (
                (4, dict(at_ms=6001)), (4, dict(local="host", transport="udp")),
                (5, dict(remote="host")), (5, dict(role="viewer")),
                (6, dict(at_ms=10010)), (6, dict(route_epoch=1)), (6, dict(route_epoch=3)),
                (6, dict(elapsed_ms=950)), (6, dict(transport="tls")),
                (6, dict(limit_ok=0)), (6, dict(sender_ok=0)), (6, dict(sender_count=0)),
                (6, dict(sender_failures=1)), (6, dict(adaptive_write=1)),
                (6, dict(sender_limit_bps=12000000)), (6, dict(limit_bps=12000000)),
                (7, dict(at_ms=16000)), (7, dict(paint_fps="0")), (7, dict(receive_fps=0)),
                (7, dict(paint_fps="NaN")), (7, dict(route="direct"))):
            rows = timeline()
            rows[index].update(changes)
            with self.subTest(index=index, changes=changes), self.assertRaises(ValueError):
                verify(rows)

    def test_additional_events(self):
        rows = timeline()
        again = dict(rows[6], at_ms=12000, elapsed_ms=11950)
        self.assertEqual(verify(rows[:7] + [again] + rows[7:])["after"]["limit_ms"], 11000)
        with self.assertRaises(ValueError):
            verify(rows[:7] + [dict(again, sender_ok=0)] + rows[7:])
        with self.assertRaises(ValueError):
            verify(rows + [dict(rows[0], at_ms=20000)])
        with self.assertRaises(ValueError):
            verify(rows[:4] + [dict(r, at_ms=r["at_ms"] + 10000) for r in rows[:4]])
