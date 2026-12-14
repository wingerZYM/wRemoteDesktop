"""Start an isolated broker and verify requests using the exported trust mode."""
import base64
from contextlib import contextmanager
import hashlib
import http.client
from pathlib import Path
import socket
import ssl
import subprocess
import time


def windows_client(bin_dir, role):
    unified = bin_dir / "wRemoteDesktop.exe"
    if unified.is_file():
        return unified
    return bin_dir / ("wRDHost.exe" if role == "host" else "wRDViewer.exe")


@contextmanager
def broker(bin_dir, state, *, options=(), env=None):
    profile = state / "signaling.conf"
    old = profile.stat().st_mtime_ns if profile.exists() else None
    server = subprocess.Popen([bin_dir / "wRDSignaling.exe", "--port=0",
                               f"--state-dir={state}", "--allow-anonymous-hosts", *options], stdout=subprocess.PIPE, env=env)
    try:
        until = time.monotonic() + 15
        while time.monotonic() < until:
            if server.poll() is not None:
                raise RuntimeError(f"Signaling exited with {server.returncode}")
            if profile.exists() and profile.stat().st_mtime_ns != old:
                break
            time.sleep(.05)
        else:
            raise RuntimeError("Signaling did not write its profile")
        yield profile
    finally:
        if server.poll() is None:
            server.terminate()
        server.wait(timeout=10)
        server.stdout.close()


def post(profile, path, body="", token=""):
    version, ips, port, pin = profile.read_text().strip().split("|")
    if version == "RDS2" and pin == "pki":
        context = ssl.create_default_context()
    elif version == "RDS1":
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE
    else:
        raise ValueError("Unknown signaling trust mode")
    for ip in ips.split(","):
        try:
            transport = socket.create_connection((ip, int(port)), timeout=3)
            break
        except OSError:
            continue
    else:
        raise RuntimeError("Broker unreachable")
    with transport, context.wrap_socket(transport, server_hostname=ip) as tls:
        actual = base64.urlsafe_b64encode(hashlib.sha256(tls.getpeercert(True)).digest()).rstrip(b"=")
        if version == "RDS1" and actual.decode() != pin:
            raise RuntimeError("Test broker pin mismatch")
        payload = body.encode("ascii")
        header = f"POST {path} HTTP/1.1\r\nHost: {ip}:{port}\r\nContent-Length: {len(payload)}\r\n"
        if token:
            header += f"Authorization: Bearer {token}\r\n"
        tls.sendall((header + "\r\n").encode("ascii") + payload)
        reply = http.client.HTTPResponse(tls)
        reply.begin()
        return reply.status, reply.read()


def wsl_path(path):
    path = path.resolve(strict=True)
    return "/mnt/" + path.drive[0].lower() + path.as_posix()[2:]


def make_full_invitation(profile, code):
    status, token = post(profile, "/assist/claim", code)
    if status != 200:
        raise RuntimeError("Cannot claim code for full invitation")
    return "RDI" + profile.read_text().strip()[3:] + "|" + token.decode("ascii") + "|" + code


def bad_profile(profile):
    fields = profile.read_text().strip().split("|")
    if fields[0] == "RDS2":
        # Exercise pin rejection separately from the PKI trust-chain tests.
        fields[0], fields[3] = "RDS1", "A" * 43
    else:
        fields[3] = ("A" if fields[3][0] != "A" else "B") + fields[3][1:]
    path = profile.with_name("wrong-pin.conf")
    path.write_text("|".join(fields), encoding="ascii")
    return path
