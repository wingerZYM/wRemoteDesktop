"""Exercise room admission on an isolated Linux broker. Host/Viewer checks need X11."""
import argparse
from contextlib import contextmanager
import http.client
import os
from pathlib import Path
import queue
import re
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading
import time

from signaling_fixture import post
from verify_linux_signaling import running


ISSUER = Path(__file__).resolve().parents[1] / "tools/host_grant.py"


@contextmanager
def service(binary, *flags):
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        with running([binary, f"--state-dir={state}", "--listen-address=127.0.0.1",
                      "--port=0", *flags]) as port:
            yield state, state / "signaling.conf", port


def issue(state, profile, name, ttl=300):
    path = state / name
    grant_id = subprocess.check_output([
        sys.executable, ISSUER, "--grants-dir", state / "host-grants", "issue",
        "--profile", profile.read_text().strip(), "--ttl-seconds", str(ttl),
        "--out", path], text=True).strip()
    assert re.fullmatch(r"g-[A-Za-z0-9_-]{43}", grant_id)
    assert path.stat().st_mode & 0o077 == 0
    return grant_id, path


def revoke(state, grant_id):
    subprocess.run([sys.executable, ISSUER, "--grants-dir", state / "host-grants",
                    "revoke", grant_id], check=True)


def secret(path):
    return path.read_text().splitlines()[1]


def verify_grants(binary):
    with service(binary, "--max-rooms=1") as (state, profile, port):
        paths = ("/assist/open-lease", "/assist/open")
        for path in paths:
            assert post(profile, path)[0] == 403
        _, expiring = issue(state, profile, "expiring", ttl=2)
        token = secret(expiring)
        status, lease = post(profile, paths[0], token=token)
        assert status == 200
        time.sleep(2.1)
        for path in paths:
            assert post(profile, path, token=token)[0] == 403
        grant_id, valid = issue(state, profile, "valid")
        assert post(profile, paths[0], token=secret(valid))[0] == 503
        revoke(state, grant_id)
        for path in paths:
            assert post(profile, path, token=secret(valid))[0] == 403
        assert post(profile, "/assist/renew", token=lease.decode())[0] == 200
        assert post(profile, "/assist/end", token=lease.decode())[0] == 200
        assert post(profile, "/assist/renew", token=lease.decode())[0] == 401
        _, valid = issue(state, profile, "replacement")
        assert post(profile, "/assist/open", token=secret(valid))[0] == 200
    print("PASS both TLS creation paths, expiration, live revocation, capacity, renewal and end", flush=True)


def verify_worker_budget(binary):
    # Worker budget, rather than room count, limits this configuration.
    with service(binary, "--max-rooms=8", "--max-workers=5") as (state, profile, _):
        _, grant = issue(state, profile, "workers")
        status, lease = post(profile, "/assist/open-lease", token=secret(grant))
        assert status == 200
        assert post(profile, "/assist/open-lease", token=secret(grant))[0] == 503
        assert post(profile, "/assist/renew", token=lease.decode())[0] == 200
        assert post(profile, "/assist/end", token=lease.decode())[0] == 200
        assert post(profile, "/assist/open-lease", token=secret(grant))[0] == 200
    print("PASS worker budget reserves short requests and releases room capacity", flush=True)


def verify_sources(binary, trusted):
    flags = ["--http-loopback", "--advertise-host=localhost", "--opens-per-minute=1",
             "--claim-misses-per-minute=1"]
    if trusted:
        flags.append("--trusted-proxy-ip=127.0.0.1")
    with service(binary, *flags) as (state, profile, port):
        _, grant = issue(state, profile, "source-test")
        def request(path, source, token=None, data=b"", supplied_ip=None):
            headers = {"X-Real-IP": source if supplied_ip is None else supplied_ip}
            if token:
                headers["Authorization"] = "Bearer " + token
            origin = "127.0.0.1" if trusted else source
            conn = http.client.HTTPConnection("127.0.0.1", port, timeout=4, source_address=(origin, 0))
            try:
                conn.request("POST", path, body=data, headers=headers)
                reply = conn.getresponse()
                return reply.status, reply.read()
            finally:
                conn.close()
        first = "127.0.0.2"
        second = "127.0.0.3"
        if trusted:
            assert request("/assist/probe", first, supplied_ip="")[0] == 400
        status, lease = request("/assist/open-lease", first, secret(grant))
        assert status == 200
        assert request("/assist/open-lease", first, secret(grant),
                       supplied_ip=first if trusted else second)[0] == 429
        assert request("/assist/claim", first, data=b"000000000000")[0] == 404
        assert request("/assist/claim", first, data=b"000000000000")[0] == 429
        assert request("/assist/claim", second, data=b"000000000000")[0] == 404
        assert request("/assist/open-lease", second, secret(grant))[0] == 200
        assert request("/assist/end", first, lease.decode())[0] == 200
    print("PASS independent open and claim limits by", "trusted proxy" if trusted else "socket peer", flush=True)


def verify_host(binary, host, viewer):
    with service(binary, "--max-rooms=1") as (state, profile, port):
        grant_id, file = issue(state, profile, "host")
        _, other = issue(state, profile, "other")
        args = [host, "--host-session", f"--signaling-config={profile}"]
        env = dict(os.environ, WRD_HOST_GRANT_FILE=str(file), XDG_SESSION_TYPE="x11")
        with subprocess.Popen(args, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL) as proc:
            events = queue.Queue()
            def drain():
                for line in proc.stdout:
                    events.put(line.strip())
                events.put(b"EOF")
            reader = threading.Thread(target=drain, daemon=True)
            reader.start()
            try:
                ready = events.get(timeout=20)
                assert re.fullmatch(rb"READY [0-9]{12}", ready), ready.split()[:1]
                assert post(profile, "/assist/open-lease", token=secret(other))[0] == 503
                revoke(state, grant_id)
                assert post(profile, "/assist/open-lease", token=secret(file))[0] == 403
                # Remaining registered for longer than the 30s lease proves
                # the production Host renews at capacity after grant revocation.
                time.sleep(32)
                assert post(profile, "/assist/open-lease", token=secret(other))[0] == 503
                with subprocess.Popen([viewer, "--first-frame", f"--signaling-config={profile}"],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=subprocess.DEVNULL) as client:
                    try:
                        client.stdin.write(ready[6:] + b"\n")
                        client.stdin.flush()
                        deadline = time.monotonic() + 20
                        while True:
                            event = events.get(timeout=max(.1, deadline-time.monotonic()))
                            if event == b"CONSENT_REQUIRED":
                                break
                            assert event != b"EOF" and time.monotonic() < deadline, event.split()[:1]
                        assert post(profile, "/assist/claim", ready[6:].decode())[0] == 404
                        proc.terminate()
                        assert proc.wait(timeout=12) == 0
                        reader.join(timeout=2)
                        remaining = []
                        while not events.empty():
                            remaining.append(events.get_nowait())
                        assert b"REVOKED" in remaining
                    finally:
                        if client.poll() is None:
                            client.terminate()
                        client.wait(timeout=10)
            finally:
                if proc.poll() is None:
                    proc.kill()
        status, lease = post(profile, "/assist/open-lease", token=secret(other))
        assert status == 200
        denied = subprocess.run(args, env=env, capture_output=True, timeout=15)
        assert denied.returncode and b"ADMISSION_DENIED" in denied.stdout.splitlines()
        full = subprocess.run(args, env=dict(env, WRD_HOST_GRANT_FILE=str(other)), capture_output=True, timeout=15)
        assert full.returncode and b"CAPACITY_FULL" in full.stdout.splitlines()
        # This bearer is still valid on the server. A local audience mismatch
        # must take precedence over its otherwise observable capacity response.
        mismatch = state / "another-profile"
        mismatch.write_text(other.read_text().replace("127.0.0.1", "example.invalid"))
        wrong = subprocess.run(args, env=dict(env, WRD_HOST_GRANT_FILE=str(mismatch)),
                               capture_output=True, timeout=15)
        assert wrong.returncode and b"ADMISSION_DENIED" in wrong.stdout.splitlines()
        assert post(profile, "/assist/end", token=lease.decode())[0] == 200
        _, expiring = issue(state, profile, "host-expiring", ttl=1)
        time.sleep(1.1)
        expired = subprocess.run(args, env=dict(env, WRD_HOST_GRANT_FILE=str(expiring)),
                                 capture_output=True, timeout=15)
        assert expired.returncode and b"ADMISSION_DENIED" in expired.stdout.splitlines()
    print("PASS real Host/Viewer: one-time code, renewal beyond TTL at capacity, end, revoked and full status", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--host", type=Path)
    parser.add_argument("--viewer", type=Path)
    args = parser.parse_args()
    if bool(args.host) != bool(args.viewer):
        parser.error("supply both --host and --viewer")
    verify_grants(args.binary.resolve())
    verify_worker_budget(args.binary.resolve())
    verify_sources(args.binary.resolve(), False)
    verify_sources(args.binary.resolve(), True)
    if args.host:
        verify_host(args.binary.resolve(), args.host.resolve(), args.viewer.resolve())
