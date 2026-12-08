#!/usr/bin/env python3
"""One public signaling/TURN health sample (Linux, Python 3.11+)."""
import argparse
import asyncio
import contextlib
import http.client
import io
import ipaddress
import json
import math
import os
import socket
import ssl
import struct
import sys
import time
from pathlib import Path

from monitor_alerts import monitor_state, notify

PATHS = ("https", "https_no_alpn", "turn_tls", "stun_tcp", "stun_udp")
COOKIE = 0x2112A442

# libc resolution can outlive socket timeouts. Give it a killable process.
RESOLVE = """import json, socket, sys
rows = socket.getaddrinfo(sys.argv[1], 0, int(sys.argv[2]), socket.SOCK_STREAM)
print(json.dumps([row[4][0] for row in rows]))
"""


async def resolve(host, family, timeout):
    process = await asyncio.create_subprocess_exec(
        sys.executable, "-I", "-c", RESOLVE, host, str(int(family)),
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
    try:
        async with asyncio.timeout(timeout):
            data, _ = await process.communicate()
    finally:
        if process.returncode is None:
            with contextlib.suppress(ProcessLookupError):
                process.kill()
            await process.wait()
    if process.returncode:
        raise OSError("name resolution failed")
    return json.loads(data)


def elapsed_ms(start):
    return round((time.monotonic() - start) * 1000, 1)


class UnexpectedReply(ValueError):
    """Error text created locally without copying wire data."""


class ResponseBytes(io.BytesIO):
    def makefile(self, *args):
        return self


async def check_https(reader, writer, host, port):
    authority = host if port == 443 else f"{host}:{port}"
    writer.write(f"POST /assist/probe HTTP/1.1\r\nHost: {authority}\r\n"
                 "Content-Length: 0\r\nConnection: close\r\n\r\n".encode("ascii"))
    await writer.drain()
    # The service returns two bytes. Handle chunked HTTP and short TCP reads.
    data = bytearray()
    while chunk := await reader.read(4096):
        data.extend(chunk)
        if len(data) > 16384:
            raise UnexpectedReply("oversized probe reply")
    with http.client.HTTPResponse(ResponseBytes(data)) as reply:
        reply.begin()
        if reply.status != 200 or reply.read(3) != b"RD":
            raise UnexpectedReply(f"unexpected probe response (HTTP {reply.status})")


def check_binding(packet, tid):
    if len(packet) < 20:
        raise UnexpectedReply("short STUN response")
    kind, length, cookie, transaction = struct.unpack("!HHI12s", packet[:20])
    if (kind, cookie, transaction) != (0x0101, COOKIE, tid) or length % 4 or length != len(packet)-20:
        raise UnexpectedReply("invalid STUN Binding response")


async def udp_binding(ip, port, packet, tid):
    loop = asyncio.get_running_loop()
    family = socket.AF_INET6 if ":" in ip else socket.AF_INET
    with socket.socket(family, socket.SOCK_DGRAM) as sock:
        sock.setblocking(False)
        await loop.sock_connect(sock, (ip, port))
        for wait in (1, None):
            await loop.sock_sendall(sock, packet)
            try:
                async with asyncio.timeout(wait):
                    check_binding(await loop.sock_recv(sock, 65535), tid)
                return
            except TimeoutError:
                if wait is None:
                    raise


async def stream_binding(reader, writer, packet, tid):
    writer.write(packet)
    await writer.drain()
    head = await reader.readexactly(20)
    length = int.from_bytes(head[2:4], "big")
    check_binding(head + await reader.readexactly(length), tid)


def certificate(expires, warn_days):
    days = (ssl.cert_time_to_seconds(expires) - time.time()) / 86400
    level = "critical" if days < 3 else "warning" if days < warn_days else "ok"
    return {"status": level, "days_left": round(days, 2), "not_after": expires}


async def probe(args, name, ip, dns_ms, tls_context):
    times = {"dns": dns_ms}
    cert = {"status": "unknown"}
    start = time.monotonic()
    phase = "udp" if name == "stun_udp" else "tcp"
    stage = start
    writer = None
    tid = os.urandom(12)
    packet = struct.pack("!HHI12s", 1, 0, COOKIE, tid)
    try:
        async with asyncio.timeout(max(0, args.timeout - dns_ms / 1000)):
            if name == "stun_udp":
                await udp_binding(ip, args.turn_port, packet, tid)
                times["udp"] = elapsed_ms(start)
            else:
                port = args.port if tls_context else args.turn_port
                reader, writer = await asyncio.open_connection(ip, port)
                times["tcp"] = elapsed_ms(start)
                if tls_context:
                    phase = "tls"
                    stage = time.monotonic()
                    await writer.start_tls(tls_context, server_hostname=args.host)
                    times["tls"] = elapsed_ms(stage)
                    expires = writer.get_extra_info("ssl_object").getpeercert()["notAfter"]
                    cert = certificate(expires, args.cert_warn_days)
                phase = "http" if name.startswith("https") else "stun"
                stage = time.monotonic()
                if phase == "http":
                    await check_https(reader, writer, args.host, port)
                else:
                    await stream_binding(reader, writer, packet, tid)
                times[phase] = elapsed_ms(stage)
        total = dns_ms + elapsed_ms(start)
        result = {"status": "ok"}
        if name.startswith("https") and total > 6000:
            result = {"status": "warning", "reason": "over_client_6s_budget"}
    except (OSError, ValueError, EOFError, http.client.HTTPException) as exc:
        times[phase] = elapsed_ms(stage)
        if isinstance(exc, ssl.SSLCertVerificationError):
            cert = {"status": "critical", "verify_code": exc.verify_code}
        level = "warning" if name in ("stun_tcp", "stun_udp") else "critical"
        reason = str(exc) if isinstance(exc, UnexpectedReply) else type(exc).__name__
        result = {"status": level, "phase": phase, "reason": reason}
    finally:
        if writer:
            writer.close()
    result.update(total_ms=round(dns_ms + elapsed_ms(start), 1), stages_ms=times)
    return result, cert


async def sample_family(args, version, contexts):
    prefix = f"ipv{version}."
    family = socket.AF_INET if version == 4 else socket.AF_INET6
    start = time.monotonic()
    results = {prefix + key: {"status": "unknown"} for key in (*PATHS, "https_cert", "turn_cert")}
    try:
        addresses = await resolve(args.host, socket.AF_UNSPEC if args.system_dns else family,
                                  args.timeout)
        ip = next((a for a in addresses if ipaddress.ip_address(a).version == version), None)
        if not ip:
            raise OSError(f"no IPv{version} address")
    except (OSError, ValueError) as exc:
        results[prefix+"dns"] = {"status": "critical", "reason": str(exc) or type(exc).__name__,
                                 "total_ms": elapsed_ms(start)}
        return results
    dns_ms = elapsed_ms(start)
    results[prefix+"dns"] = {"status": "ok", "address": ip, "total_ms": dns_ms}
    responses = await asyncio.gather(*(probe(args, name, ip, dns_ms, contexts.get(name))
                                       for name in PATHS))
    for name, (result, cert) in zip(PATHS, responses):
        results[prefix+name] = result
        if name == "https":
            results[prefix+"https_cert"] = cert
        if name == "turn_tls":
            results[prefix+"turn_cert"] = cert
    return results


async def sample(args):
    contexts = {}
    for name, alpn in (("https", "http/1.1"), ("https_no_alpn", None), ("turn_tls", "stun.turn")):
        ctx = ssl.create_default_context(cafile=args.ca)
        if alpn:
            ctx.set_alpn_protocols([alpn])
        contexts[name] = ctx
    versions = (4, 6) if args.family == "both" else (int(args.family),)
    rows = await asyncio.gather(*(sample_family(args, v, contexts) for v in versions))
    return {k: v for row in rows for k, v in row.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="wrd.alundra.uk")
    parser.add_argument("--port", type=int, default=443)
    parser.add_argument("--turn-port", type=int, default=3478)
    parser.add_argument("--family", choices=("4", "6", "both"), default="both")
    parser.add_argument("--system-dns", action="store_true", help="use the OS dual-family lookup before filtering")
    parser.add_argument("--ca", help="private test CA file")
    parser.add_argument("--timeout", type=float, default=10)
    parser.add_argument("--cert-warn-days", type=int, default=14)
    parser.add_argument("--state", type=Path, help="persist alert transitions across samples")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    if not (0 < args.port < 65536 and 0 < args.turn_port < 65536 and
            math.isfinite(args.timeout) and args.timeout > 0 and args.cert_warn_days >= 3):
        parser.error("invalid port, timeout or certificate warning threshold")
    with monitor_state(args.state):
        checks = asyncio.run(sample(args))
        report = {"host": args.host, "port": args.port, "turn_port": args.turn_port,
                  "sample_time": int(time.time()), "checks": checks}
        if args.json:
            print(json.dumps(report, ensure_ascii=False), flush=True)
        else:
            for component, details in checks.items():
                print(component, json.dumps(details, ensure_ascii=False), flush=True)
        if args.state:
            notify(args.state, report, os.environ.get("WRD_MONITOR_WEBHOOK"))
        return 3 if any(v["status"] in ("warning", "critical") for v in checks.values()) else 0


if __name__ == "__main__":
    sys.exit(main())
