"""Convert pinned UDP loss receipts into input for release_acceptance_test --network."""
import hashlib
import json
from pathlib import Path
import re

from field_results import require, unique
import replay_video
from verify_route_switch import selected_pair


ROLES = ("host", "viewer")


def timeline(rows, turn_kbps=12000, receive_mbps=None, loss_ms=None):
    """Keep endpoint event order. Only GTest decides where playback starts."""
    require(300 <= turn_kbps <= 100000, "invalid relay policy")
    by_role = {side: [r for r in rows if r["role"] == side] for side in ROLES}
    groups = {}
    resolutions = {}
    viewer_before = None
    first, = (r["at_ms"] for r in by_role["viewer"] if r["event"] == "FIRST_FRAME")
    for side, events in by_role.items():
        require(len({(r["connection"], r["error_ms"]) for r in events}) == 1,
                "changed connection or clock")
        groups[side] = []
        for r in events:
            if r["event"] == "ICE_SELECTED":
                groups[side].append((r, []))
            elif r["event"] == "ICE_RESOLVED":
                key = (side, r["generation"])
                require(groups[side] and r["generation"] == len(groups[side]) and
                        groups[side][-1][0]["remote"] == "prflx" and key not in resolutions,
                        "stale ICE resolution")
                resolutions[key] = r["remote"]
            elif r["event"] == "FIRST_FRAME":
                require(side == "viewer" and groups[side], "missing initial path")
                viewer_before = len(groups[side])
            else:
                require(groups[side], "sample before ICE")
                groups[side][-1][1].append(r)
    phases = []
    elapsed = -1
    for (h, samples), (v, paints) in zip(groups["host"], groups["viewer"], strict=True):
        generation = len(phases) + 1
        for side, peer in (("host", v), ("viewer", h)):
            resolved = resolutions.get((side, generation))
            if resolved:
                require((resolved == "relay") == (peer["local"] == "relay"),
                        "resolved candidate conflicts with peer")
        route, limit = selected_pair(dict(host=h, viewer=v), turn_kbps, receive_mbps)
        phase = dict(host=h["at_ms"], viewer=v["at_ms"], relay=route == "relay",
                     samples=[], paints=[], viewer_before=generation <= viewer_before)
        for r in samples + paints:
            peer = h if r["role"] == "host" else v
            require(r["transport"] == peer["transport"] and r["route"] == route,
                    "route disagrees with local ICE")
        for r in samples:
            replay_video.validate_limit(r, limit)
            require(r["streams"] and r["elapsed_ms"] > elapsed, "invalid Host sequence")
            elapsed = r["elapsed_ms"]
            phase["samples"].append([r["at_ms"], r["route_epoch"]])
        for r in paints:
            phase["paints"].append([r["at_ms"], r["receive_fps"] > 0 and r["paint_fps"] > 0])
        phases.append(phase)
    return dict(first=first, error=sum(events[0]["error_ms"] for events in by_role.values()),
                loss=loss_ms, phases=phases)


def receipt(records):
    from normalize_route_switch import extract

    def one(event, role=None):
        row, = (r for r in records if r["event"] == event and r.get("role") == role)
        return row

    require(all(isinstance(r, dict) and r.get("event") in (
        "start", "clock", "live", "change", "endpoint", "stop_requested", "alignment",
        "exit", "strict_unmet", "clean") for r in records), "unexpected receipt event")
    start = one("start")
    require(records[0] == start and start["mode"] == "block" and
            re.fullmatch(r"[0-9a-f]{64}", start["exe"]) and
            re.fullmatch(r"[0-9]{2,4}", start["baseline"]), "wrong receipt")
    change, stop = one("change"), one("stop_requested")["ms"]
    require(one("live")["ms"] < change["ms"] < stop and
            change["allow_udp"] is False and records[-1] == one("clean") and
            records[-1]["complete"] is True, "incomplete receipt")
    endpoints = [r for r in records if r["event"] == "endpoint"]
    require(all(r["role"] in ROLES for r in endpoints), "unknown endpoint")
    rows, loss = [], []
    for role in ROLES:
        clock, exit_row = one("alignment", role), one("exit", role)
        offset, error = clock["origin_ms"], clock["error_ms"]
        require(type(offset) is int and type(error) is int and error >= 0 and
                exit_row["code"] == exit_row["ssh"] == 0 and exit_row["error"] is None,
                "missing clock or unclean exit")
        probes = [r for r in records if r["event"] == "clock" and r["role"] == role]
        require(len(probes) == 2 and probes[0]["ms"] < change["ms"] < probes[1]["ms"] <= stop
                and all(p["probes"] > 0 and 0 <= p["rtt_bound_ms"] <=
                        2 * (error - abs(p["origin_ms"] - offset)) for p in probes),
                "inconsistent clock bounds")
        common = dict(role=role, error_ms=error, connection=1)
        events = [r for r in endpoints if r["role"] == role]
        kinds = [r["kind"] for r in events]
        require(kinds.count("START") == kinds.count("END") == 1 and kinds[-1] == "END"
                and events[-1]["fields"]["rc"] == 0 and kinds.count("APPROVED") == int(role == "host")
                and kinds.index("START") < kinds.index("ICE_SELECTED")
                and (role != "host" or kinds.index("START") < kinds.index("APPROVED") <
                     kinds.index("ICE_SELECTED")), "missing start, approval or end")
        links = [r for r in events if r["kind"] == "LINK"]
        require([r["fields"]["udp"] for r in links] == [True, False] and
                change["ms"] <= links[1]["ms"] < stop, "missing UDP interruption")
        loss.append(links[1]["stamp"] + offset)
        previous = -1
        for r in events:
            stamp, event, payload = r["stamp"], r["kind"], r["fields"]
            require(type(stamp) is int and stamp >= previous, "clock moved backwards")
            previous = stamp
            at = stamp + offset
            if event == "START":
                require(payload == start["exe"], "wrong executable")
            elif event in ("STOPPED", "DISCONNECTED", "CONNECTION_FAILED", "END"):
                require(at - error >= stop and r["ms"] >= stop, "call ended before requested stop")
            elif event in ("LINK", "TRAFFIC", "READY", "APPROVED", "MOVING"):
                continue
            else:
                if event in ("ICE_SELECTED", "FIRST_FRAME"):
                    require(at + error < stop, "uncertain selection at shutdown")
                text = payload if isinstance(payload, str) else json.dumps(payload)
                fields = extract(event, text, common)
                if fields is not None and at + error < stop:
                    rows.append(dict(common, at_ms=at, event=event, **fields))
    return timeline(rows, loss_ms=max(loss))


def load(receipts):
    cases = {}
    for name, pin in receipts:
        data = Path(name).read_bytes()
        require(hashlib.sha256(data).hexdigest() == pin, "changed receipt")
        records = [json.loads(line, object_pairs_hook=unique) for line in data.splitlines()]
        require(records, "empty receipt")
        row = receipt(records)
        case = "playback_" + records[0]["baseline"] + "_" + pin[:12]
        require(case not in cases, "duplicate receipt")
        cases[case] = dict(receipt=pin, **row)
    lines = [str(len(cases))]
    lines.extend(f"{name} {json.dumps(row, allow_nan=False)}" for name, row in cases.items())
    return "\n".join(lines) + "\n", dict(network=list(cases))
