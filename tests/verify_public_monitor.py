"""Exercise alert delivery through an isolated HAProxy, coturn, and signaling service."""
import argparse
from contextlib import contextmanager, ExitStack
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time

from verify_signaling_logging import post, service

ROOT = Path(__file__).resolve().parents[1]


def certificate(tmp, name, days):
    cert, key = tmp / (name + ".crt"), tmp / (name + ".key")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                    "-subj", "/CN=" + name, "-addext", "subjectAltName=DNS:localhost",
                    "-days", str(days), "-keyout", key, "-out", cert], check=True,
                   capture_output=True)
    return cert, key


@contextmanager
def serving(handler, tls=None):
    with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
        if tls:
            server.socket = tls.wrap_socket(server.socket, server_side=True)
        t = threading.Thread(target=server.serve_forever)
        t.start()
        try:
            yield server.server_port
        finally:
            server.shutdown()
            t.join()


@contextmanager
def daemon(cmd, log):
    with log.open("wb") as f, subprocess.Popen(cmd, stderr=f, stdout=f) as proc:
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(5)
                except subprocess.TimeoutExpired:
                    proc.kill()


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def runtime_command(path, cmd):
    with socket.socket(socket.AF_UNIX) as s:
        s.settimeout(3)
        s.connect(str(path))
        s.sendall((cmd + "\n").encode())
        s.shutdown(socket.SHUT_WR)
        assert not s.recv(4096).strip(), cmd


def verify(args, tmp):
    received = []
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

    class Webhook(Handler):
        def do_POST(self):
            event = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.headers["Idempotency-Key"] == event["event_id"]
            received.append(event)
            self.send_response(204)
            self.end_headers()

    class Https(Handler):
        def do_POST(self):
            status, body = post(signaling_port, self.path)
            self.send_response(status)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body.encode())

    full_cert, full_key = certificate(tmp, "https-monitor-fixture", 60)
    turn_cert, turn_key = certificate(tmp, "turn-monitor-fixture", 20)
    ca = tmp / "ca.pem"
    ca.write_bytes(full_cert.read_bytes() + turn_cert.read_bytes())
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(full_cert, full_key)
    tls.set_alpn_protocols(["http/1.1"])
    state = tmp / "state"
    state.mkdir(mode=0o700)
    with ExitStack() as stack:
        _, signaling_port = stack.enter_context(service(args.binary.resolve(), state,
                os.environ.copy(), f"--log-file={tmp/'signaling.log'}", "--log-level=info"))
        https_port = stack.enter_context(serving(Https, tls))
        hook_port = stack.enter_context(serving(Webhook))
        public_port = args.port or free_port()
        turn_port, tls_port = free_port(), free_port()
        config = tmp / "turn.conf"
        config.write_text(f"""listening-ip=127.0.0.1
relay-ip=127.0.0.1
listening-port={turn_port}
tls-listening-port={tls_port}
realm=localhost
use-auth-secret
static-auth-secret={secrets.token_hex(32)}
cert={turn_cert}
pkey={turn_key}
pidfile={tmp}/turn.pid
userdb={tmp}/turn.db
log-file=stdout
no-cli
no-dtls
no-rfc5780
no-multicast-peers
relay-threads=1
""")
        turn = stack.enter_context(daemon([args.turnserver, "-c", config], tmp / "turn.log"))
        admin = tmp / "control.sock"
        config = tmp / "haproxy.cfg"
        config.write_text(f"""global
    stats socket {admin} mode 600 level admin
defaults
    mode tcp
    timeout connect 2s
    timeout client 5s
    timeout server 5s
frontend shared
    bind 127.0.0.1:{public_port}
    tcp-request inspect-delay 2s
    tcp-request content accept if {{ req.ssl_hello_type 1 }}
    use_backend turn_tls if {{ req.ssl_sni -i localhost }} {{ req.ssl_alpn -m str stun.turn }}
    default_backend https
backend https
    server web 127.0.0.1:{https_port}
backend turn_tls
    server relay 127.0.0.1:{tls_port}
""")
        proxy = stack.enter_context(daemon([args.haproxy, "-db", "-f", config], tmp / "proxy.log"))
        env = dict(os.environ, WRD_MONITOR_WEBHOOK=f"http://127.0.0.1:{hook_port}/alert")
        def sample(label, state_file, expected_rc, days=14):
            p = subprocess.run([sys.executable, "-B", args.probe,
                    "--host", "localhost", "--port", str(public_port), "--turn-port", str(turn_port),
                    "--family", "4", "--ca", ca, "--state", state_file, "--json",
                    "--cert-warn-days", str(days)], env=env, capture_output=True, text=True, timeout=22)
            assert p.returncode == expected_rc, (label, p.stdout, p.stderr)
            checks = json.loads(p.stdout)["checks"]
            levels = {k.removeprefix("ipv4."): v["status"] for k, v in checks.items()}
            print(label, "HTTPS", levels["https"], "TURN/TLS", levels["turn_tls"],
                  "TURN-cert", levels["turn_cert"], "delivered", len(received), flush=True)
            return levels

        # Wait for both isolated daemons before beginning the measured sequence.
        for port in (public_port, tls_port):
            deadline = time.monotonic()+8
            while True:
                assert turn.poll() is None and proxy.poll() is None, "fixture daemon exited"
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=.2):
                        break
                except OSError:
                    assert time.monotonic() < deadline, "fixture listener did not start"
                    time.sleep(.05)
        path = tmp / "monitor.json"
        assert set(sample("baseline", path, 0).values()) == {"ok"} and not received
        runtime_command(admin, "disable server turn_tls/relay")
        for n in (1, 2, 3):
            checks = sample(f"failure {n}", path, 3)
            assert checks.pop("turn_tls") == "critical"
            assert checks.pop("turn_cert") == "unknown" and set(checks.values()) == {"ok"}
            assert len(received) == (0 if n == 1 else 1)
        runtime_command(admin, "enable server turn_tls/relay")
        for n in (1, 2):
            assert set(sample(f"restored {n}", path, 0).values()) == {"ok"}
            assert len(received) == 2
        assert [(m["component"], m["event"]) for m in received] == [
            ("ipv4.turn_tls", "alert"), ("ipv4.turn_tls", "recovered")]
        received.clear()
        cert_state = tmp / "expiry.json"
        for n in (1, 2):
            checks = sample(f"expiry {n}", cert_state, 3, days=30)
            assert checks.pop("turn_cert") == "warning" and set(checks.values()) == {"ok"}
            assert len(received) == 1
        assert received[0]["component"] == "ipv4.turn_cert"
        assert set(sample("expiry cleared", cert_state, 0).values()) == {"ok"}
        assert len(received) == 2 and received[-1]["event"] == "recovered"
        print("PASS isolated split-443 failure, independent certificates and webhook recovery")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--probe", type=Path, default=ROOT / "tools/probe_public.py")
    parser.add_argument("--haproxy", default="haproxy")
    parser.add_argument("--turnserver", default="turnserver")
    parser.add_argument("--port", type=int, default=0, help="isolated shared listener (default ephemeral)")
    args = parser.parse_args()
    with TemporaryDirectory() as folder:
        verify(args, Path(folder))
