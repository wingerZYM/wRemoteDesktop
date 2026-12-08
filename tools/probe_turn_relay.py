"""Verify one authenticated UDP allocation through the public TURN/TLS frontend."""
import argparse
import asyncio
import base64
import hashlib
import hmac
import http.client
import ipaddress
import json
import os
from pathlib import Path
import socket
import ssl
import struct
import subprocess
import time

from monitor_alerts import monitor_state, notify
from probe_public import resolve
from turn_credential import rsa

COOKIE = bytes.fromhex("2112a442")
HEADER = struct.Struct("!HH4s12s")
USERNAME, INTEGRITY, ERROR, LIFETIME = 6, 8, 9, 13
PEER, DATA, REALM, NONCE, RELAY, FAMILY, TRANSPORT = 18, 19, 20, 21, 22, 23, 25
CREDENTIAL_PATH = "/.well-known/wrd-turn-monitor"


class ProtocolError(ValueError):
    """Only locally generated descriptions are safe to log."""


def attr(kind, value):
    return struct.pack("!HH", kind, len(value)) + value + bytes(-len(value) % 4)


def packet(kind, tid, body, key=None):
    header = HEADER.pack(kind, len(body) + (24 if key else 0), COOKIE, tid)
    message = header + body
    return message + attr(INTEGRITY, hmac.digest(key, message, "sha1")) if key else message


def exact(sock, size):
    result = bytearray()
    while len(result) < size:
        data = sock.recv(size - len(result))
        if not data:
            raise EOFError("connection closed")
        result.extend(data)
    return bytes(result)


def receive(sock, key=None):
    header = exact(sock, HEADER.size)
    kind, size, cookie, tid = HEADER.unpack(header)
    if cookie != COOKIE or size % 4 or size > 8192:
        raise ProtocolError("invalid TURN header")
    data = exact(sock, size)
    attrs = {}
    offset = 0
    verified = False
    while offset < size:
        tag, n = struct.unpack_from("!HH", data, offset)
        end = offset + 4 + n
        if end > size or tag in attrs:
            raise ProtocolError("invalid TURN attributes")
        value = data[offset + 4:end]
        if key and tag == INTEGRITY:
            covered = HEADER.pack(kind, end, COOKIE, tid) + data[:offset]
            if not hmac.compare_digest(hmac.digest(key, covered, "sha1"), value):
                raise ProtocolError("response integrity failed")
            verified = True
        if not verified:  # Post-integrity attributes cannot affect the result.
            attrs[tag] = value
        offset = (end + 3) & ~3
    if key and not verified:
        raise ProtocolError("missing response integrity")
    return kind, tid, attrs


def xor_ip(packed, tid):
    return bytes(a ^ b for a, b in zip(packed, COOKIE + tid))


def addr(ip, port, tid):
    return struct.pack("!BBH", 0, 1 if ip.version == 4 else 2, port ^ 0x2112) + xor_ip(ip.packed, tid)


def unpack_addr(value, tid):
    if (len(value), value[:2]) not in ((8, b"\x00\x01"), (20, b"\x00\x02")):
        raise ProtocolError("invalid TURN address")
    return ipaddress.ip_address(xor_ip(value[4:], tid)), int.from_bytes(value[2:4], "big") ^ 0x2112


def fetch(host, port, private_key, ip, context):
    # Pin this connection to the same DNS result and family as the TURN trial.
    with socket.create_connection((ip, port), timeout=6) as raw, context.wrap_socket(
            raw, server_hostname=host) as sock:
        sock.sendall(f"GET {CREDENTIAL_PATH} HTTP/1.1\r\nHost: {host}\r\nConnection: close\r\n\r\n".encode("ascii"))
        with http.client.HTTPResponse(sock) as response:
            response.begin()
            if response.status != 200:
                raise ProtocolError(f"credential HTTP {response.status}")
            sealed = response.read(513)
    if len(sealed) != 384:
        raise ProtocolError("expected RSA-3072 credential envelope")
    user, password = json.loads(rsa(False, private_key, sealed))
    expiry, name = user.split(":", 1)
    if name != "wrd-monitor" or not 10 <= int(expiry) - time.time() <= 190:
        raise ProtocolError("credential validity outside probe window")
    if len(base64.b64decode(password, validate=True)) != 20:
        raise ProtocolError("invalid credential")
    return user.encode("ascii"), password.encode("ascii")


class Allocation:
    def __init__(self, sock, username, password, version):
        self.sock = sock
        self.key = None
        self.auth = b""
        self.props = (attr(TRANSPORT, b"\x11\0\0\0") + attr(FAMILY, bytes([1 if version == 4 else 2, 0, 0, 0]))
                      + attr(LIFETIME, struct.pack("!I", 60)))
        tid = os.urandom(12)
        sock.sendall(packet(3, tid, self.props))
        kind, returned, a = receive(sock)
        if (kind, returned, a.get(ERROR, b"")[2:4]) != (0x113, tid, b"\4\1"):
            raise ProtocolError("expected TURN challenge")
        self.auth = attr(USERNAME, username) + attr(REALM, a[REALM]) + attr(NONCE, a[NONCE])
        self.key = hashlib.md5(b":".join((username, a[REALM], password))).digest()

    def request(self, kind, body):
        tid = os.urandom(12)
        self.sock.sendall(packet(kind, tid, self.auth + body(tid), self.key))
        reply, echoed, values = receive(self.sock, self.key)
        if (reply, echoed) != (kind + 0x100, tid):
            raise ProtocolError("TURN request refused or mismatched transaction")
        return tid, values


def exchange(sock, family, public_peer, user, password, result, hold):
    result["phase"] = "authenticate"
    allocation = Allocation(sock, user, password, public_peer.version)
    result["phase"] = "allocate"
    tid, reply = allocation.request(3, lambda _: allocation.props)
    result["allocated"] = True
    try:
        if len(reply[LIFETIME]) != 4 or not int.from_bytes(reply[LIFETIME], "big"):
            raise ProtocolError("invalid allocation lifetime")
        result["lifetime_s"] = int.from_bytes(reply[LIFETIME], "big")
        relay, port = unpack_addr(reply[RELAY], tid)
        # Deployments may use a separate relay IP. Never send to a different
        # network in response to data in a probe response.
        if relay != ipaddress.ip_address(sock.getpeername()[0]) or not port:
            raise ProtocolError("unexpected relay endpoint")
        result["phase"] = "permission"
        allocation.request(8, lambda tx: attr(PEER, addr(public_peer, 0, tx)))
        with socket.socket(family, socket.SOCK_DGRAM) as peer:
            peer.settimeout(5)
            peer.connect((str(relay), port))
            # Opening the NAT mapping first also discovers the actual peer port.
            result["phase"] = "peer_to_client"
            outbound = os.urandom(32)
            peer.send(outbound)
            kind, tx, data = receive(sock)
            address, mapped_port = unpack_addr(data[PEER], tx)
            if kind != 0x17 or address != public_peer or not mapped_port or data[DATA] != outbound:
                raise ProtocolError("peer payload or endpoint mismatch")
            result["peer_to_client_bytes"] = len(outbound)
            result["phase"] = "client_to_peer"
            inbound = os.urandom(32)
            tx = os.urandom(12)
            sock.sendall(packet(0x16, tx, attr(PEER, addr(address, mapped_port, tx)) + attr(DATA, inbound)))
            if peer.recv(1024) != inbound:
                raise ProtocolError("return payload mismatch")
            result["client_to_peer_bytes"] = len(inbound)
            if hold:
                time.sleep(hold)
    finally:
        # Preserve the failing data phase, even when cleanup also fails.
        try:
            _, values = allocation.request(4, lambda _: attr(LIFETIME, bytes(4)))
            if values.get(LIFETIME) != bytes(4):
                raise ProtocolError("release not acknowledged")
            result["released"] = True
        except (KeyError, OSError, EOFError, ValueError) as exc:
            result["released"] = False
            result["release_error"] = type(exc).__name__
            if result.get("client_to_peer_bytes"):
                result["phase"] = "release"
                raise


def sample(host, port, peer_ip, private_key, hold):
    result = {"status": "critical", "phase": "dns", "allocated": False}
    start = time.monotonic()
    try:
        family = socket.AF_INET if peer_ip.version == 4 else socket.AF_INET6
        ip = asyncio.run(resolve(host, family, 5))[0]
        ctx = ssl.create_default_context()
        result["phase"] = "credential"
        user, password = fetch(host, port, private_key, ip, ctx)
        result["phase"] = "turn_tls"
        ctx.set_alpn_protocols(["stun.turn"])
        with socket.create_connection((ip, port), timeout=6) as raw, ctx.wrap_socket(
                raw, server_hostname=host) as sock:
            # Some coturn versions route on the offered ALPN without echoing it.
            if sock.selected_alpn_protocol() not in (None, "stun.turn"):
                raise ProtocolError("unexpected TLS protocol")
            exchange(sock, family, peer_ip, user, password, result, hold)
        result.update(status="ok", phase="complete")
    except (ValueError, OSError, KeyError, IndexError, EOFError, subprocess.SubprocessError,
            http.client.HTTPException) as exc:
        result["reason"] = str(exc) if isinstance(exc, ProtocolError) else type(exc).__name__
    result["total_ms"] = round((time.monotonic() - start) * 1000, 1)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="wrd.alundra.uk")
    parser.add_argument("--port", type=int, default=443)
    parser.add_argument("--peer-ip", type=ipaddress.ip_address, required=True)
    parser.add_argument("--private-key", type=Path, required=True)
    parser.add_argument("--state", type=Path)
    parser.add_argument("--hold", type=int, choices=range(0, 16), default=0,
                        help="seconds to hold a verified allocation for a manual capacity sample")
    args = parser.parse_args()
    with monitor_state(args.state):
        result = sample(args.host, args.port, args.peer_ip, args.private_key, args.hold)
        report = {"host": args.host, "port": args.port, "turn_port": 3478,
                  "sample_time": int(time.time()), "checks": {f"ipv{args.peer_ip.version}.relay": result}}
        print(json.dumps(report), flush=True)
        if args.state:
            notify(args.state, report, None)
        return 0 if result["status"] == "ok" else 3


if __name__ == "__main__":
    raise SystemExit(main())
