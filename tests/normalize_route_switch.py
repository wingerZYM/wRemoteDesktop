"""Merge two timestamped, filtered test logs and verify one in-session route switch."""
import argparse
import json
from pathlib import Path
import re

from field_results import interop_proof, require, unique
import replay_video
import verify_route_switch as switch


# Only normalized values used by the verifier may leave the collector.
HOST_KEYS = (*replay_video.BASE, "route", "transport", "limit_bps", "limit_ok",
             "sender_limit_bps", "sender_ok", "sender_count", "sender_failures",
             "encoded_frames", "encoder_request_bps")


def extract(event, payload, common):
    role = common["role"]
    if event == "FIRST_FRAME" and role == "viewer" and payload in ("", "null"):
        return {}
    if event == "ICE_RESOLVED":
        fields = unique([part.split("=", 1) for part in payload.split()])
        require(re.fullmatch(r"[1-9][0-9]*", fields["generation"]) and
                fields["remote"] in ("host", "srflx", "relay"), "invalid resolution")
        return dict(generation=int(fields["generation"]), remote=fields["remote"])
    if event in ("ICE_SELECTED", "VIDEO_LIMIT", "VIDEO_SENDER_LIMIT"):
        data = unique([part.split("=", 1) for part in payload.split()])
    elif (event, role) in (("VIDEO_SAMPLE", "host"), ("DIAG", "viewer")):
        data = json.loads(payload, object_pairs_hook=unique)
    else:
        # Never silently drop a disconnect, a new connection, or a second header.
        raise ValueError("unexpected event")
    require(isinstance(data, dict) and not data.keys() & common.keys(), "ambiguous event identity")
    if event == "ICE_SELECTED":
        return {k: data[k] for k in ("local", "remote", "transport")}
    if event in ("VIDEO_LIMIT", "VIDEO_SENDER_LIMIT"):
        require(data.get("ok") == "1", "limit write failed")
        return None
    if event == "VIDEO_SAMPLE":
        replay_video.validate_mode(data, "off")
        sample, = replay_video.parse([payload.encode()])
        return dict(schema=1, **{k: sample[k] for k in HOST_KEYS if k in sample})
    return dict(route=data["route"], transport=data["transport"],
                receive_fps=switch.frame_rate(data, "receive_fps"),
                paint_fps=switch.frame_rate(data, "paint_fps"))


def read_endpoint(path, role):
    require(path.is_file() and path.stat().st_size <= 10 * 1024 * 1024, "invalid log size")
    with path.open(encoding="utf-8") as stream:
        header = json.loads(stream.readline(), object_pairs_hook=unique)
        require(isinstance(header, dict) and header.get("role") == role
                and header.get("source") in ("synthetic", "field")
                and re.fullmatch(r"run-[A-Za-z][A-Za-z0-9-]{0,31}", str(header.get("run")))
                and not re.search(r"[0-9]{12}", header["run"])
                and all(type(header.get(k)) is int and 0 < header[k] < 1000000
                        for k in ("session", "connection"))
                and type(header.get("offset_ms")) is int
                and type(header.get("error_ms")) is int and header["error_ms"] >= 0
                and header.get("unit") in ("ms", "us"), "missing anonymous identity or clock evidence")
        common = {k: header[k] for k in ("role", "source", "run", "session", "connection", "error_ms")}
        if (connection := interop_proof(header)):
            common["interop"] = connection
        previous = -1
        for number, line in enumerate(stream, 2):
            try:
                stamp, event, *fields = line.strip().split(maxsplit=2)
                payload = fields[0] if fields else ""
                require(re.fullmatch(r"[0-9]{1,18}", stamp), "invalid timestamp")
                stamp = int(stamp)
                require(stamp >= previous, "time moved backwards")
                previous = stamp
                offset = header["offset_ms"]
                at = (stamp if header["unit"] == "ms" else stamp // 1000) + offset
                fields = extract(event, payload, common)
            except (ValueError, KeyError, TypeError, IndexError, RecursionError):
                raise ValueError(f"invalid or unexpected {role} event at line {number}") from None
            if fields is not None:
                yield dict(common, at_ms=at, event=event, **fields)


def endpoints(host, viewer):
    rows = [*read_endpoint(host, "host"), *read_endpoint(viewer, "viewer")]
    require(rows and len({(r["source"], r["run"], r["session"]) for r in rows}) == 1,
            "missing or unrelated endpoint logs")
    require(all(r.get("interop") == rows[0].get("interop") for r in rows),
            "inconsistent endpoint interop evidence")
    return rows


def normalize(host, viewer, limit_kbps=12000, receive_mbps=None):
    rows = endpoints(host, viewer)
    require(not any(r["event"] == "FIRST_FRAME" for r in rows), "use --playback with FIRST_FRAME")
    rows.sort(key=lambda r: r["at_ms"])
    origin = rows[0]["at_ms"]
    selected, first_limit = set(), None
    output = []
    for row in rows:
        row["at_ms"] -= origin
        if row["event"] == "ICE_SELECTED":
            if len(selected) == 2:
                selected.clear()
                first_limit = None
            selected.add(row["role"])
        elif row["event"] == "VIDEO_SAMPLE" and first_limit is None:
            first_limit = row["at_ms"] + row["error_ms"]
        elif row["event"] == "DIAG":
            # Early diagnostic ticks may describe the old five-second window.
            # They cannot provide a successful paint on the new route.
            if first_limit is None or row["at_ms"] - row["error_ms"] <= first_limit + switch.PAINT_WINDOW_MS:
                continue
        output.append(row)
    result = switch.verify(output, limit_kbps, receive_mbps)
    return output, result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("host", "viewer", "output"):
        parser.add_argument("--" + flag, type=Path, required=True)
    parser.add_argument("--playback", action="store_true", help="write --network GTest input")
    parser.add_argument("--limit-kbps", type=int, default=12000)
    parser.add_argument("--receive-mbps", type=int, choices=(2, 5, 10, 20))
    args = parser.parse_args()
    try:
        if args.playback:
            from playback_evidence import timeline
            rows = endpoints(args.host, args.viewer)
            origin = min(r["at_ms"] for r in rows)
            for row in rows:
                row["at_ms"] -= origin
            case = timeline(rows, args.limit_kbps, args.receive_mbps)
            with args.output.open("x", encoding="utf-8") as stream:
                print(1, file=stream)
                print("playback_call", json.dumps(case, allow_nan=False), file=stream)
            return
        events, result = normalize(args.host, args.viewer, args.limit_kbps, args.receive_mbps)
        with args.output.open("x", encoding="utf-8") as stream:
            for row in events:
                print(json.dumps(row, allow_nan=False), file=stream)
    except (OSError, ValueError, TypeError, RecursionError) as exc:
        parser.error(f"insufficient evidence: {exc}")
    print(json.dumps(dict(source=events[0]["source"], **result)))


if __name__ == "__main__":
    main()
