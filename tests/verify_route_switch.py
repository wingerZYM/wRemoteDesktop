"""Check one direct/relay change in a normalized, single-call JSONL timeline."""
import argparse
import json
from pathlib import Path
import re

import replay_video
from session_report import relay_limit


CANDIDATES = ("host", "srflx", "prflx", "relay")
PAINT_WINDOW_MS = 5000  # diagnostics::ReadLocked counts distinct frames over five seconds.


def selected_pair(ice, turn_kbps, receive_mbps):
    host, viewer = ice["host"], ice["viewer"]
    for local, peer in ((host, viewer), (viewer, host)):
        # NAT can change the reported non-relay candidate type on the far side.
        if (local.get("local") not in CANDIDATES or local.get("remote") not in CANDIDATES
                or (local["local"] == "relay") != (peer.get("remote") == "relay")
                or local.get("transport") not in ("udp", "tcp", "tls")
                or (local["transport"] == "tls" and local["local"] != "relay")):
            raise ValueError("inconsistent ICE candidates or transport")
    if "relay" not in (host["local"], viewer["local"]):
        if host["transport"] != viewer["transport"]:
            raise ValueError("inconsistent direct transport")
        return "direct", (receive_mbps or 100) * 1000000
    # The Viewer can be the only endpoint with a stream-oriented TURN leg.
    return "relay", min(relay_limit(row["transport"], turn_kbps, receive_mbps)
                        for row in ice.values())


def frame_rate(row, key):
    value = str(row.get(key))
    if not re.fullmatch(r"[0-9]{1,6}(?:\.[0-9]+)?", value):
        raise ValueError("invalid Viewer frame rate")
    return float(value)


def verify(events, turn_kbps=12000, receive_mbps=None):
    if not 300 <= turn_kbps <= 100000 or receive_mbps not in (None, 2, 5, 10, 20):
        raise ValueError("invalid fixed policy")
    session = None
    connections = {}
    phases = []
    ice = {}
    previous_ms = elapsed = -1
    last_evidence = selected_until = limit_until = -1
    for row in events:
        if not isinstance(row, dict) or any(type(row.get(k)) is not int or row[k] < 0
                                            for k in ("session", "connection", "at_ms")):
            raise ValueError("missing session, connection or time")
        if session is None:
            session = row["session"]
        role, at, event = row.get("role"), row["at_ms"], row.get("event")
        error = row.get("error_ms", 0)
        if type(error) is not int or error < 0:
            raise ValueError("invalid clock uncertainty")
        if (role not in ("host", "viewer") or session != row["session"]
                or connections.setdefault(role, row["connection"]) != row["connection"]):
            raise ValueError("changed session or endpoint")
        if at < previous_ms:
            raise ValueError("unordered timeline")
        previous_ms = at
        if event == "ICE_SELECTED":
            if at - error <= last_evidence and last_evidence >= 0:
                raise ValueError("uncertain switch order")
            if len(ice) == 2:
                if len(phases) != 1 or at <= phases[0].get("paint_ms", at):
                    raise ValueError("missing initial playback or multiple switches")
                ice = {}
            if role in ice:
                raise ValueError("missing peer ICE selection")
            ice[role] = row
            selected_until = max(selected_until, at + error)
            if len(ice) == 2:
                route, limit = selected_pair(ice, turn_kbps, receive_mbps)
                if phases and route == phases[0]["route"]:
                    raise ValueError("no direct/relay transition")
                phases.append(dict(route=route, limit_bps=limit, selected_ms=at,
                                   transports={k: v["transport"] for k, v in ice.items()}))
            continue

        if len(ice) != 2 or at - error <= selected_until:
            raise ValueError("both ICE selections must precede the evidence")
        last_evidence = max(last_evidence, at + error)
        phase = phases[-1]
        if (row.get("route") != phase["route"]
                or row.get("transport") != phase["transports"][role]):
            raise ValueError("evidence disagrees with selected pair")
        if event == "VIDEO_SAMPLE" and role == "host":
            sample, = replay_video.parse([json.dumps(row).encode()])
            replay_video.validate_mode(sample, "off")
            replay_video.validate_limit(sample, phase["limit_bps"])
            epoch = sample["route_epoch"]
            if (not epoch or not sample["streams"] or sample["elapsed_ms"] <= elapsed
                    or epoch != phase.get("route_epoch", epoch)
                    or (len(phases) == 2 and epoch != phases[0]["route_epoch"] + 1)):
                raise ValueError("missing or discontinuous Host route evidence")
            elapsed = sample["elapsed_ms"]
            phase["route_epoch"] = epoch
            if "limit_ms" not in phase:
                phase["limit_ms"] = at
                limit_until = at + error
        elif event == "DIAG" and role == "viewer":
            if ("limit_ms" not in phase or at - error - limit_until <= PAINT_WINDOW_MS
                    or frame_rate(row, "receive_fps") <= 0 or frame_rate(row, "paint_fps") <= 0):
                raise ValueError("missing fresh Viewer receive and paint evidence")
            phase["paint_ms"] = at
        else:
            raise ValueError("unexpected event or endpoint, possible reconnect")
    if len(ice) != 2 or len(phases) != 2 or "paint_ms" not in phases[-1]:
        raise ValueError("incomplete switch timeline")
    return dict(before=phases[0], after=phases[1])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("timeline", type=Path)
    parser.add_argument("--limit-kbps", type=int, default=12000)
    parser.add_argument("--receive-mbps", type=int, choices=(2, 5, 10, 20))
    args = parser.parse_args()
    try:
        with args.timeline.open("rb") as source:
            if args.timeline.stat().st_size > 10 * 1024 * 1024:
                raise ValueError("timeline too large")
            result = verify((json.loads(line) for line in source), args.limit_kbps, args.receive_mbps)
    except (OSError, RecursionError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps(result))


if __name__ == "__main__":
    main()
