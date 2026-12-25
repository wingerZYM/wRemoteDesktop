"""Summarize isolated wRD session JSONL, preserving incomplete or failed runs."""
import argparse
import json
from math import ceil
from pathlib import Path
from statistics import median

from session_endurance import check_endurance


VIDEO_COUNTERS = ("feedback_sequences", "capture_samples", "cuts", "raises")


def distribution(values):
    values = sorted(values)
    result = dict(n=len(values), median=median(values), worst=max(values))
    if len(values) >= 20:
        result["p95"] = values[ceil(.95 * len(values)) - 1]
    return result


def relay_limit(transport, limit_kbps, receive_mbps, override_mbps=None, ignored=False):
    limit = limit_kbps * 1000
    if transport in ("tcp", "tls"):
        limit = min(limit, 5500000)
    if override_mbps is not None and override_mbps not in (2, 5, 10, 20):
        raise ValueError("Invalid receive limit override")
    saved = min(limit, receive_mbps * 1000000) if receive_mbps else limit
    if not ignored and override_mbps is None:
        return saved
    explicit = min(limit, override_mbps * 1000000) if override_mbps else None
    if ignored and explicit == limit:
        raise ValueError("Choose an override lower than the relay ceiling")
    actual = limit if ignored else explicit
    if not receive_mbps or saved == actual or saved == explicit:
        raise ValueError("Choose a saved receive limit distinguishable from the comparison budget")
    return actual


def valid_relay(start, row):
    transport = start.get("transport")
    if transport not in ("udp", "tcp", "tls") or row.get("route") != transport:
        return False
    expected = ["relay", "relay", transport]
    if row.get("ice") != {"host": expected, "viewer": expected}:
        return False
    # Legacy TLS runs recorded ICE only. Never infer port 443 from that alone.
    if "tls_port" in start or "client_ports" in row:
        if (transport != "tls" or start.get("tls_port") != 443 or start["interrupt"]
                or row.get("mode") not in ("default", "off")
                or row.get("client_ports") != {"host": 443, "viewer": 443}
                or row.get("udp_blocked") is not True or row.get("first_frame") is not True
                or type(row.get("moving_paints")) is not int
                or not 2 <= row["moving_paints"] <= row.get("paint_samples", 0)
                or type(row.get("median_motion_fps")) not in (int, float)
                or not 0 < row["median_motion_fps"] < float("inf")):
            return False
    override = start.get("override_receive_mbps")
    ignored = start.get("expect_ignored_limit", False)
    if start.get("legacy_signaling_version") and start.get("limit_kbps") != 12000:
        return False
    if start.get("h264_only") and row.get("codec") != "H264":
        return False
    if ignored and (start.get("versions", {}).get("viewer") != "2.3.8"
                    or row.get("mode") not in ("default", "off")):
        return False
    comparison = override is not None or ignored or start.get("h264_only")
    if comparison and (start["interrupt"] or row.get("mode") not in ("default", "off", "observe")):
        return False
    hardware = start.get("expect_hardware")
    if "av1_repeat_trial" in start or "trial_extensions" in row or "trial_active_samples" in row:
        arm = start.get("av1_repeat_trial")
        mode = row.get("mode")
        active = row.get("trial_active_samples")
        extensions = row.get("trial_extensions")
        binaries = start.get("binaries", [])
        if (arm not in ("A", "B") or mode not in ("default", "off") or start["interrupt"]
                or transport != "tcp" or row.get("codec") != "AV1" or row.get("backend") != "libaom"
                or not isinstance(binaries, list) or len(binaries) != 2
                or not binaries[0] or binaries[0] != binaries[1]
                or type(active) is not int or not 0 <= active < row.get("samples", 0)
                or type(extensions) is not int or extensions < 0):
            return False
        eligible = arm == "B" and mode == "default" and 0 < row.get("first_limit", 0) <= 2000000
        if bool(active) != eligible or bool(extensions) != eligible:
            return False
    if start["interrupt"]:
        return not (start.get("expect_software") or hardware) and row.get("elapsed_ms", -1) >= 0
    if row.get("samples", 0) < 2 or min(row.get("frames", 0), row.get("paint_samples", 0)) < 1:
        return False
    if row.get("mode") == "on-feedback" or any(k in row for k in VIDEO_COUNTERS):
        if any(type(row.get(k)) is not int or not 0 <= row[k] <= row["samples"]
               for k in VIDEO_COUNTERS):
            return False
        if row["cuts"] + row["raises"] > row["samples"]:
            return False
        if row.get("mode") == "on-feedback":
            if transport == "udp" or (row["capture_samples"] and not row["feedback_sequences"]):
                return False
        elif row["capture_samples"] or row["feedback_sequences"]:
            return False
        if row.get("mode") in ("default", "off") and (row["cuts"] or row["raises"]):
            return False
    if comparison or row.get("mode") in ("default", "off"):
        try:
            limit = relay_limit(transport, start["limit_kbps"], start.get("receive_mbps"),
                                override, ignored)
        except ValueError:
            return False
        if row.get("first_limit") != limit:
            return False
    require_vp9 = start.get("prefer_codec") == "vp9" and not start.get("h264_only")
    if require_vp9 and row.get("codec") != "VP9":
        return False
    if row.get("codec") == "VP9" and (require_vp9 or start.get("expect_software")):
        backend = row.get("backend")
        decoder = row.get("vp9_decoder")
        if backend not in ("libvpx", "hardware") or row.get("vp9_decoded") is not True:
            return False
        if backend == "hardware" and (start.get("expect_software") or
                                      row.get("encoder_path") not in ("vea", "native")):
            return False
        # Older software-only reports predate per-role backend fields.
        if not (backend == "libvpx" and "vp9_decoder" not in row):
            if decoder not in ("libvpx", "VA-API", "D3D11", "VideoToolbox-hardware"):
                return False
    elif start.get("expect_software"):
        backend = {"AV1": "libaom", "H264": "OpenH264"}.get(row.get("codec"))
        reason = row.get("fallback", {}).get("encoder")
        if not backend or row.get("backend") != backend or reason not in (
                "unsupported-profile", "encode-error", "keyframe-dropped", "timeout"):
            return False
    if hardware:
        if (hardware not in ("native", "vea") or row.get("backend") != "hardware"
                or row.get("encoder_path") != hardware):
            return False
    return True


def summary(events):
    if not events or events[0]["event"] != "start":
        raise ValueError("missing start record")
    first = events[0]
    passed = [r for r in events if r["event"] in ("passed", "disconnected")]
    failures = sum(r["event"] == "failed" for r in events)
    modes = first.get("modes", [])
    count = first["rounds"] * (len(modes) or first.get("directions", 1))
    complete = (events[-1]["event"] == "complete" and not failures and len(passed) == count
                and count > 0 and sum(e["event"] == "start" for e in events) == 1
                and sum(e["event"] == "complete" for e in events) == 1)
    result = dict(complete=complete, passed=len(passed), expected=count, failures=failures)
    if modes:
        expected = [f"{n+1:03}-{i+1:02}-{mode}" for n in range(first["rounds"])
                    for i, mode in enumerate(modes)]
        result["complete"] &= [r["tag"] for r in passed] == expected
        # Older relay logs lack per-endpoint ICE evidence.
        if "av1_repeat_trial" in first:
            result["av1_repeat_trial"] = first["av1_repeat_trial"]
        if "tls_port" in first:
            result["tls_port"] = first["tls_port"]
        if "transport" in first or "av1_repeat_trial" in first or any("ice" in r for r in passed):
            result["transport"] = first.get("transport")
            result["complete"] &= all(valid_relay(first, row) for row in passed)
        if first["interrupt"]:
            result["complete"] &= all(r["event"] == "disconnected" for r in passed)
            if passed:
                result["disconnect_ms"] = distribution([r["elapsed_ms"] for r in passed])
        else:
            result["complete"] &= [r["mode"] for r in passed] == modes * first["rounds"]
            result["paint_fps"] = {}
            for mode in sorted(set(modes)):
                group = [r for r in passed if r["mode"] == mode]
                values = [r["median_motion_fps"] for r in group]
                if values:
                    result["paint_fps"][mode] = dict(n=len(values), median=median(values),
                                                     worst=min(values))
                if group and all(type(r.get(k)) is int for r in group for k in VIDEO_COUNTERS):
                    result.setdefault("video_counts", {})[mode] = {
                        k: sum(r[k] for r in group) for k in VIDEO_COUNTERS}
    elif "messages" in first:
        expected = [(n+1, i) for n in range(first["rounds"]) for i in range(first["directions"])]
        result["complete"] &= [(r["round"], r["host_index"]) for r in passed] == expected
        if first.get("playback") is not None:
            expected_audio = {"default": "AUDIO_READY", "on": "AUDIO_READY",
                              "off": "AUDIO_UNAVAILABLE"}.get(first["playback"])
            result["complete"] &= bool(expected_audio) and all(
                r.get("audio") == [expected_audio] for r in passed)
        result["receipts"] = sum(r["messages"] for r in passed)
        result["complete"] &= all(r["messages"] == first["messages"] for r in passed)
    else:
        result["complete"] &= all(r["round"] == n+1 and r["host_index"] == n % 2
                                  for n, r in enumerate(passed))
        if passed:
            result["connect_ms"] = distribution([r["connect_ms"] for r in passed])
            result["last_launchers"] = [{"swap_kib": None, **item}
                                        for item in passed[-1]["launchers"]]
    if not modes:
        check_endurance(result, events)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+")
    args = parser.parse_args()
    ok = True
    for index, path in enumerate(args.logs):
        try:
            with path.open() as stream:
                result = summary([json.loads(line) for line in stream])
        except (OSError, KeyError, ValueError, TypeError, AttributeError):
            result = dict(complete=False, invalid=True)
        print(json.dumps(dict(input=index, **result)))
        ok &= result["complete"]
    raise SystemExit(0 if ok else 1)


if __name__ == "__main__":
    main()
