"""Exercise a sealed credential, a real coturn allocation, recovery, and metering."""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
import hashlib
import hmac
import ipaddress
import json
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from verify_public_monitor import certificate, daemon, free_port

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from probe_turn_relay import exchange, ProtocolError
from turn_credential import issue, rsa
from turn_stats import allocations, rate


def run(turnserver, tmp):
    provider = tmp / "private.pem"
    public = tmp / "public.pem"
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072",
                    "-out", provider], check=True, capture_output=True)
    subprocess.run(["openssl", "pkey", "-in", provider, "-pubout", "-out", public],
                   check=True, capture_output=True)
    cfg = tmp / "turn.conf"
    cert, key = certificate(tmp, "coturn", 1)
    port, tls, cli = free_port(), free_port(), free_port()
    secret = secrets.token_hex(32)
    password = secrets.token_hex(32)
    cfg.write_text(f"""listening-ip=127.0.0.1
relay-ip=127.0.0.1
listening-port={port}
tls-listening-port={tls}
realm=localhost
use-auth-secret
static-auth-secret={secret}
cert={cert}
pkey={key}
pidfile={tmp}/turn.pid
userdb={tmp}/turn.db
cli-ip=127.0.0.1
cli-port={cli}
cli-password={password}
allow-loopback-peers
no-dtls
no-rfc5780
no-multicast-peers
relay-threads=1
""")
    envelope = tmp / "envelope"
    issue(cfg, public, envelope)
    user, pwd = json.loads(rsa(False, provider, envelope.read_bytes()))
    assert len(envelope.read_bytes()) == 384 and user.encode() not in envelope.read_bytes()
    assert int(user.split(":")[0]) - int(time.time()) in range(175, 181)
    assert base64.b64decode(pwd) == hmac.digest(secret.encode(), user.encode(), hashlib.sha1)
    context = ssl.create_default_context(cafile=cert)
    context.set_alpn_protocols(["stun.turn"])

    def trial(hold, peer, result):
        with socket.create_connection(("127.0.0.1", tls), timeout=3) as raw, context.wrap_socket(
                raw, server_hostname="localhost") as sock:
            exchange(sock, socket.AF_INET, ipaddress.ip_address(peer),
                     user.encode(), pwd.encode(), result, hold)

    def wait_count(expected):
        stop = time.monotonic() + 4
        while time.monotonic() < stop:
            try:
                if allocations(cli, password.encode()) == expected:
                    return
            except ConnectionRefusedError:
                pass
            time.sleep(.08)
        raise AssertionError(f"coturn allocation count did not reach {expected}")

    with daemon([turnserver, "-c", cfg], tmp / "turn.log"), ThreadPoolExecutor(1) as pool:
        wait_count(0)
        result = {}
        future = pool.submit(trial, 2, "127.0.0.1", result)
        wait_count(1)
        future.result(8)
        wait_count(0)
        assert result["released"] and result["client_to_peer_bytes"] == result["peer_to_client_bytes"] == 32
        failed = {}
        try:
            trial(0, "127.0.0.2", failed)
            raise AssertionError("unexpected data-path success")
        except (TimeoutError, ProtocolError):
            assert failed["released"] and failed["phase"] == "peer_to_client"
        wait_count(0)
    initial = {"epoch": ["boot", 1], "peer": 100, "client": 100, "monotonic": 1}
    end = dict(initial, client=1100, peer=1000100, monotonic=3)
    assert rate(initial, end)["egress_mbps"] == 4.004
    assert not rate({}, initial) and not rate(end, initial)
    assert not rate(initial, dict(end, epoch=["new", 1]))
    assert not rate(initial, dict(end, peer=50))
    print("PASS sealed credential, two-way 32-byte payload, allocations 0 -> 1 -> 0, "
          "failed data path releases allocation, egress deltas and counter resets")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--turnserver", default="turnserver")
    args = parser.parse_args()
    with TemporaryDirectory() as tmp:
        run(args.turnserver, Path(tmp))
