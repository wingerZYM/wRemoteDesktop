"""Check headless Linux startup, identity permissions, locking and shutdown."""
import argparse
import base64
import hashlib
import http.client
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path
import selectors
import shutil
import socket
import ssl
import stat
import subprocess
from tempfile import TemporaryDirectory

from signaling_fixture import post
from verify_product_version import product_version


@contextmanager
def running(command, *, env=None, stderr=None, expected_version=None):
    proc = subprocess.Popen(command, stdout=subprocess.PIPE, env=env, stderr=stderr)
    try:
        with selectors.DefaultSelector() as poll:
            poll.register(proc.stdout, selectors.EVENT_READ)
            if not poll.select(15):
                raise RuntimeError("Service did not become ready")
            ready = proc.stdout.readline().split()
            if ready[:2] != [b"READY", b"TCP"]:
                raise RuntimeError("Unexpected startup response")
            version = expected_version or product_version()
            assert ready[-2:] == [b"wRDSignaling", version.encode("ascii")]
        yield int(ready[2].rstrip(b"."))
    finally:
        proc.terminate()
        try:
            status = proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
        proc.stdout.close()
        if status:
            raise RuntimeError(f"Service exited with {status}")


def verify(binary):
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        command = [binary, "--listen-address=127.0.0.1", "--port=0", f"--state-dir={state}"]
        identity = state / "signaling.identity"
        profile = state / "signaling.conf"
        with running(command):
            assert stat.S_IMODE(identity.stat().st_mode) == 0o600
            pin = profile.read_text().strip().split("|")[-1]
            assert post(profile, "/assist/claim", "000000000000")[0] == 404
            assert subprocess.run(command, timeout=5).returncode != 0
        with running(command):
            assert profile.read_text().strip().split("|")[-1] == pin
            assert post(profile, "/assist/claim", "000000000000")[0] == 404
        identity.chmod(0o644)
        assert subprocess.run(command, timeout=5).returncode != 0
        print("PASS Linux TLS, private file mode, exclusive state, SIGTERM and persistent identity")


def verify_endpoints(binary):
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        command = [binary, f"--state-dir={state}", "--listen-address=127.0.0.1",
                   "--listen-port=0", "--advertise-port=443"]
        name = "signaling.example.test"
        profile = state / "signaling.conf"
        with running([*command, f"--advertise-host={name}"]) as actual_port:
            version, advertised, port, pin = profile.read_text().strip().split("|")
            assert (version, advertised, port) == ("RDS1", name, "443")
            assert actual_port != 443
        identity = (state / "signaling.identity").read_bytes()
        assert subprocess.run([*command, "--advertise-host=other.test"], timeout=5).returncode != 0
        assert (state / "signaling.identity").read_bytes() == identity
        with running([*command, f"--advertise-host={name}"]):
            assert profile.read_text().strip().split("|")[-1] == pin
    print("PASS independent bind/publish endpoints, persisted DNS SAN, mismatched identity rejected")


def verify_loopback_http(binary):
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        command = [binary, f"--state-dir={state}", "--http-loopback", "--allow-anonymous-hosts", "--listen-port=0",
                   "--advertise-host=signaling.example.test", "--advertise-port=443"]
        assert subprocess.run([*command, "--listen-address=0.0.0.0"], timeout=5).returncode != 0
        with running(command) as port:
            assert (state / "signaling.conf").read_text().strip() == "RDS2|signaling.example.test|443|pki"
            assert not (state / "signaling.identity").exists()

            def request(path, token=None):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
                try:
                    headers = {"Authorization": f"Bearer {token}"} if token else {}
                    connection.request("POST", path, headers=headers)
                    response = connection.getresponse()
                    return response.status, response.read()
                finally:
                    connection.close()

            assert request("/assist/probe") == (200, b"RD")
            assert request("/assist/open")[0] != 200
            status, token = request("/assist/open-lease")
            assert status == 200 and len(token) == 43
            token = token.decode("ascii")
            assert request("/assist/renew")[0] == 401
            assert request("/assist/renew", token)[0] == 200
            assert request("/assist/end", token)[0] == 200
            assert request("/assist/renew", token)[0] == 401
    print("PASS loopback-only HTTP, explicit lease survives socket close, authenticated renewal and revoke")


def verify_profile_selection(binary, viewer):
    with TemporaryDirectory() as tmp:
        directory = Path(tmp)
        service = directory / "server"
        service.mkdir(mode=0o700)
        private = service / "signaling.conf"
        app = directory / viewer.name
        shutil.copy2(viewer, app)
        sidecar = directory / "signaling.conf"

        def expect(reason, *options):
            result = subprocess.run([app, "--first-frame", *options], input=b"000000000000\n",
                                    capture_output=True, timeout=15)
            assert result.returncode == 2 and result.stdout.strip() == reason, (options, result)

        with running([binary, f"--state-dir={service}", "--listen-address=127.0.0.1",
                      "--advertise-host=127.0.0.1", "--port=0"]) as port:
            shutil.copyfile(private, sidecar)
            expect(b"CODE_UNAVAILABLE")
            expect(b"CONFIG_ERROR", "--signaling-config=")
            expect(b"CONFIG_ERROR", f"--signaling-config={directory / 'missing.conf'}")
            expect(b"CONFIG_ERROR", "--signaling-server=127.0.0.1:")
            # An endpoint override always uses CA trust, even over a valid pin.
            expect(b"CERT_INVALID", f"--signaling-server=127.0.0.1:{port}",
                   f"--signaling-config={private}")
            sidecar.write_text("broken", encoding="ascii")
            expect(b"CONFIG_ERROR")
            expect(b"CODE_UNAVAILABLE", f"--signaling-config={private}")
            sidecar.unlink()
            sidecar.symlink_to(directory / "missing.conf")
            expect(b"CONFIG_ERROR")
    print("PASS signaling override precedence, retained file pins, malformed and missing configuration")


def verify_pinned_responses(viewer):
    """Exercise the actual RDS1 client over TLS with alternate HTTP framing."""
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        cert, key = state / "cert.pem", state / "key.pem"
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
             "-keyout", key, "-out", cert, "-days", "1", "-subj", "/CN=127.0.0.1",
             "-addext", "subjectAltName=IP:127.0.0.1"],
            check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        der = ssl.PEM_cert_to_DER_cert(cert.read_text())
        pin = base64.urlsafe_b64encode(hashlib.sha256(der).digest()).rstrip(b"=").decode()
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(cert, key)
        config = state / "signaling.conf"

        cases = [
            (b"content-length:0", b"CODE_UNAVAILABLE"),
            (b"CoNtEnT-LeNgTh:\t0 \t", b"CODE_UNAVAILABLE"),
            (b"Content-Length: 0\r\ncontent-length: 0", b"UNREACHABLE"),
            (b"Content-Length: 0\r\ntransfer-encoding: chunked", b"UNREACHABLE"),
            (b"content-length: +0", b"UNREACHABLE"),
            (b"content-length: 257", b"UNREACHABLE"),
        ]
        for fields, expected in cases:
            with socket.socket() as listener:
                listener.bind(("127.0.0.1", 0))
                listener.listen()
                listener.settimeout(12)
                port = listener.getsockname()[1]
                config.write_text(f"RDS1|127.0.0.1|{port}|{pin}\n")

                def reply():
                    conn, _ = listener.accept()
                    with conn:
                        conn.settimeout(5)
                        with tls.wrap_socket(conn, server_side=True) as stream:
                            with stream.makefile("rb") as request:
                                assert request.readline() == b"POST /assist/claim HTTP/1.1\r\n"
                                while request.readline() not in (b"\r\n", b""):
                                    pass
                                assert request.read(12) == b"123456789012"
                            stream.sendall(b"HTTP/1.1 404 Not Found\r\n" + fields + b"\r\n\r\n")

                with ThreadPoolExecutor(max_workers=1) as pool:
                    served = pool.submit(reply)
                    result = subprocess.run(
                        [viewer, "--first-frame", f"--signaling-config={config}"],
                        input=b"123456789012\n", capture_output=True, timeout=15)
                    served.result()
                assert result.returncode == 2, result
                assert result.stdout.strip() == expected, result
    print("PASS RDS1 Viewer accepts HTTP field casing and whitespace and rejects ambiguous framing")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--viewer", type=Path, help="Also check the pinned TLS client's response parsing")
    args = parser.parse_args()
    with TemporaryDirectory() as package:
        # Exercise the deployed layout even when the build tree contains icudtl.dat.
        binary = Path(shutil.copy2(args.binary.resolve(strict=True), package))
        verify(binary)
        verify_endpoints(binary)
        verify_loopback_http(binary)
        if args.viewer:
            viewer = args.viewer.resolve(strict=True)
            verify_profile_selection(binary, viewer)
            verify_pinned_responses(viewer)
