"""Check fresh wRDSignaling capacity snapshots and report transitions to the journal."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import re
import socket
import subprocess
import sys
import time

from monitor_alerts import monitor_state, notify

STALE_SECONDS = 180
COUNTERS = ("denied_403", "limited_429", "capacity_503", "dropped_workers")
GAUGES = ("rooms", "workers")
IMMEDIATE = ("snapshot", *COUNTERS)
REQUIRED = (set(COUNTERS) - {"denied_403"}) | {"rooms", "max_rooms", "workers", "max_workers"}
PREFIX = re.compile(rb"^\[(\d{2})(\d{2})/(\d{2})(\d{2})(\d{2})\.(\d{6}):[^\]]+\] ")
FIELD = re.compile(rb"([a-z_0-9]+)=([0-9]+)")


def service_instance():
    text = subprocess.run(["systemctl", "--timestamp=unix", "show", "wrd-signaling.service",
                           "-p", "ActiveState", "-p", "InvocationID", "-p", "ExecMainStartTimestamp"],
                          capture_output=True, text=True, check=True, timeout=5).stdout
    unit = dict(line.split("=", 1) for line in text.splitlines())
    if unit["ActiveState"] != "active":
        return None
    if not re.fullmatch(r"[0-9a-f]{32}", unit["InvocationID"]):
        raise ValueError("missing signaling invocation")
    return unit["InvocationID"], int(unit["ExecMainStartTimestamp"].removeprefix("@"))


def backwards(log):
    """Yield complete lines from the tail, including those spanning a block."""
    offset = log.seek(0, 2)
    carry = b""
    boundary = False
    while offset:
        size = min(offset, 65536)
        offset -= size
        log.seek(offset)
        lines = (log.read(size) + carry).split(b"\n")
        carry = lines.pop(0)
        if lines and not boundary:
            lines.pop()  # The file can currently end in an incomplete record.
            boundary = True
        yield from reversed(lines)
    if boundary:
        yield carry


def counts(msg):
    fields = {}
    for token in msg.split()[1:]:
        pair = FIELD.fullmatch(token)
        if not pair or pair[1].decode() in fields:
            raise ValueError("malformed snapshot")
        fields[pair[1].decode()] = int(pair[2])
    if not REQUIRED <= fields.keys() or min(fields["max_rooms"], fields["max_workers"]) < 1:
        raise ValueError("incomplete snapshot")
    return fields


def recent(log, cutoff, now, previous_stamp):
    reference = datetime.fromtimestamp(now)
    rows = {}
    # delaycompress keeps the preceding day's log readable across SIGHUP.
    archives = sorted(log.parent.glob(log.name + "-????-??-??"), reverse=True)
    for path in [log, *archives[:1]]:
        try:
            f = path.open("rb")
        except FileNotFoundError:
            continue
        with f:
            for line in backwards(f):
                prefix = PREFIX.match(line)
                if not prefix:
                    continue
                month, day, hour, minute, sec, us = map(int, prefix.groups())
                year = reference.year
                if month == 12 and reference.month == 1:
                    year -= 1
                elif month == 1 and reference.month == 12:
                    year += 1
                stamp = datetime(year, month, day, hour, minute, sec, us).timestamp()
                msg = line[prefix.end():]
                if stamp < cutoff or msg.startswith((b"SIGNALING_STARTED ", b"SIGNALING_STOPPED")):
                    return sorted(rows.items())
                if not msg.startswith(b"SIGNALING_STATS "):
                    continue
                if stamp > now + 5:
                    raise ValueError("future snapshot")
                try:
                    rows[stamp] = counts(msg)
                except ValueError:
                    if rows:  # Resume as soon as a newer valid sample exists.
                        return sorted(rows.items())
                    raise
                if stamp <= previous_stamp:
                    return sorted(rows.items())
    return sorted(rows.items())


def observations(values, previous, interval, percent, warn_429, warn_403):
    checks = {}
    for name in GAUGES:
        used, limit = values[name], values["max_" + name]
        checks[name] = {"status": "warning" if used * 100 >= percent * limit else "ok",
                        "used": used, "limit": limit}
    # Across a restart or counter rollback, wait for a comparable pair.
    valid = previous is not None and interval > 0 and all(
        values[k] >= previous[k] for k in COUNTERS if k in previous and k in values)
    for name in COUNTERS:
        if not valid or name not in previous or name not in values:
            checks[name] = {"status": "unknown"}
            continue
        delta = values[name] - previous[name]
        if name in ("limited_429", "denied_403"):
            # Snapshots nominally arrive once a minute, with slight poll jitter.
            minutes = max(1, round(interval / 60))
            threshold = warn_429 if name == "limited_429" else warn_403
            status = "warning" if delta >= threshold * minutes else "ok"
        else:
            status = "critical" if delta else "ok"
        checks[name] = {"status": status, "delta": delta, "interval_s": round(interval, 1)}
    return checks


def journal_event(event, _url):
    # systemd strips the prefix and stores it as the journal PRIORITY.
    level = {"warning": 4, "critical": 2, "ok": 6}[event["status"]]
    print(f"<{level}>" + json.dumps(event), file=sys.stderr, flush=True)


def collect(log, path, percent=80, warn_429=20, warn_403=20, *, instance=service_instance, now=None):
    with monitor_state(path):
        state = json.loads(path.read_text()) if path.exists() else {}
        cursor = state.get("checkpoint", {})
        target = [socket.gethostname(), "wrd-signaling.service"]
        wall = time.time() if now is None else now

        def record(checks, stamp, checkpoint=None):
            report = {"target": target, "sample_time": stamp, "checks": checks}
            print(json.dumps(report), flush=True)
            notify(path, report, None, immediate=IMMEDIATE, checkpoint=checkpoint, send=journal_event)

        def unavailable(level, reason):
            checks = {key: {"status": "unknown"} for key in (*GAUGES, *COUNTERS)}
            checks["snapshot"] = {"status": level, "reason": reason}
            record(checks, wall)
            return 3 if level == "critical" else 0

        try:
            unit = instance()
            if unit is None:
                return unavailable("critical", "service_inactive")
            epoch, started = unit
            same = cursor.get("invocation") == epoch
            rows = recent(log, max(started, wall - STALE_SECONDS), wall, cursor["stamp"] if same else 0)
        except (OSError, KeyError, ValueError, subprocess.SubprocessError) as exc:
            return unavailable("critical", "snapshot_read_" + type(exc).__name__)
        if not rows:
            if wall - started < STALE_SECONDS:
                return unavailable("unknown", "waiting_for_first_snapshot")
            return unavailable("critical", "no_fresh_snapshot")

        if same:
            fresh = [(stamp, row) for stamp, row in rows if stamp > cursor["stamp"]]
        elif rows[0][0] - started <= 90:
            # The first minute of this process has a known zero baseline.
            cursor = {"stamp": started, "counts": dict.fromkeys(COUNTERS, 0)}
            fresh = rows
        else:
            # At installation avoid replaying old incidents. The preceding row,
            # when present, is a valid baseline for the latest interval.
            cursor = {"stamp": rows[-2][0], "counts": rows[-2][1]} if len(rows) >= 2 else {}
            fresh = rows[-1:]
        if not fresh:
            # Checking the same snapshot twice must not advance a debounce.
            record({"snapshot": {"status": "ok", "age_s": round(wall - rows[-1][0], 1)}}, wall)
            return 0

        unhealthy = False
        for stamp, row in fresh:
            interval = stamp - cursor.get("stamp", stamp)
            if (not same and state.get("checkpoint")) or interval > 90:
                # A missing minute cannot complete a consecutive occupancy alarm.
                record({key: {"status": "unknown"} for key in GAUGES}, stamp)
            checks = observations(row, cursor.get("counts"), interval, percent, warn_429, warn_403)
            checks["snapshot"] = {"status": "ok", "age_s": round(wall - stamp, 1)}
            cursor = {"invocation": epoch, "stamp": stamp, "counts": {k: row[k] for k in COUNTERS if k in row}}
            record(checks, stamp, cursor)
            same = True
            unhealthy = any(v["status"] in ("warning", "critical") for v in checks.values())
        return 3 if unhealthy else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", type=Path, default=Path("/var/log/wrd-signaling/signaling.log"))
    parser.add_argument("--state", type=Path, default=Path("/var/lib/wrd-signaling-capacity/state.json"))
    parser.add_argument("--warn-percent", type=int, default=80)
    parser.add_argument("--warn-429", type=int, default=20, help="429 responses per snapshot minute")
    parser.add_argument("--warn-403", type=int, default=20, help="denied room creations per snapshot minute")
    args = parser.parse_args()
    if not 1 <= args.warn_percent <= 100 or min(args.warn_429, args.warn_403) < 1:
        parser.error("invalid capacity threshold")
    return collect(args.log, args.state, args.warn_percent, args.warn_429, args.warn_403)


if __name__ == "__main__":
    raise SystemExit(main())
