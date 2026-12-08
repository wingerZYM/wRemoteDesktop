"""Sample authenticated coturn allocation counts and TURN egress counters."""
import argparse
import json
import math
import os
from pathlib import Path
import re
import socket
import subprocess
import time

from monitor_alerts import monitor_state, notify, save


def read_until(sock, suffix):
    reply = bytearray()
    deadline = time.monotonic() + 3
    while suffix not in reply:
        sock.settimeout(max(0.001, deadline - time.monotonic()))
        block = sock.recv(16384)
        if not block or time.monotonic() >= deadline or len(reply) > 2**20:
            raise ValueError("coturn CLI reply incomplete")
        reply.extend(block)
    return reply


def allocations(port, password):
    with socket.create_connection(("127.0.0.1", port), timeout=3) as sock:
        read_until(sock, b"Enter password: ")
        sock.sendall(password + b"\n")
        read_until(sock, b"> ")
        sock.sendall(b"pu\n")
        reply = read_until(sock, b"> ")
        match = re.search(rb"(?m)^\s*Total sessions: (\d+)\s*$", reply)
        if not match:
            raise ValueError("missing coturn allocation count")
        return int(match[1])


def egress():
    output = subprocess.run(["nft", "-j", "-a", "list", "table", "inet", "wrd_turn_meter"],
                            capture_output=True, check=True, timeout=5).stdout
    items = json.loads(output)["nftables"]
    rows = [item["counter"] for item in items if "counter" in item]
    counters = {row["name"]: row for row in rows}
    table = next(item["table"] for item in items if "table" in item)
    return {"epoch": [Path("/proc/sys/kernel/random/boot_id").read_text().strip(),
                      table["handle"], *[counters[k]["handle"] for k in ("peer", "client")]],
            "peer": counters["peer"]["bytes"], "client": counters["client"]["bytes"],
            "monotonic": time.monotonic()}


def rate(previous, current):
    elapsed = current["monotonic"] - previous.get("monotonic", 0)
    if previous.get("epoch") != current["epoch"] or elapsed <= 0:
        return {}
    peer = current["peer"] - previous["peer"]
    client = current["client"] - previous["client"]
    if min(peer, client) < 0:
        return {}
    return {"peer_delta_bytes": peer, "client_delta_bytes": client, "interval_s": round(elapsed, 3),
            "egress_mbps": round((peer + client) * 8 / elapsed / 1_000_000, 6)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cli-port", type=int, default=5766)
    parser.add_argument("--quota", type=int, required=True)
    parser.add_argument("--warn-egress-mbps", type=float, default=0)
    parser.add_argument("--directory", required=True, type=Path)
    args = parser.parse_args()
    if args.quota < 1 or not math.isfinite(args.warn_egress_mbps) or args.warn_egress_mbps < 0:
        parser.error("invalid quota or bandwidth threshold")
    state = args.directory / "alerts.json"
    with monitor_state(state):
        counters = args.directory / "counter.json"
        checks = {}
        try:
            password = (Path(os.environ["CREDENTIALS_DIRECTORY"]) / "cli-password").read_bytes().strip()
            count = allocations(args.cli_port, password)
            checks["allocations"] = {"status": "warning" if count >= .8 * args.quota else "ok",
                                     "active": count, "quota": args.quota}
        except (KeyError, OSError, ValueError) as exc:
            checks["allocations"] = {"status": "critical", "reason": type(exc).__name__}
        try:
            current = egress()
            previous = json.loads(counters.read_text()) if counters.exists() else {}
            values = rate(previous, current)
            save(counters, current)
            high = args.warn_egress_mbps and values.get("egress_mbps", 0) >= args.warn_egress_mbps
            checks["egress"] = {"status": "warning" if high else "ok" if values else "unknown",
                                "peer_bytes": current["peer"], "client_bytes": current["client"], **values}
        except (OSError, KeyError, StopIteration, ValueError, subprocess.SubprocessError) as exc:
            checks["egress"] = {"status": "critical", "reason": type(exc).__name__}
        report = {"host": socket.gethostname(), "port": args.cli_port, "turn_port": 3478,
                  "sample_time": int(time.time()), "checks": checks}
        print(json.dumps(report), flush=True)
        notify(state, report, None)
        return 3 if any(row["status"] in ("warning", "critical") for row in checks.values()) else 0


if __name__ == "__main__":
    raise SystemExit(main())
