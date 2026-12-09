"""Guest admission, shared-IP budgets and managed grants on isolated brokers."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import http.client
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import time

from verify_host_admission import issue, revoke, secret
from verify_linux_signaling import running


@contextmanager
def broker(binary, settings="", *, trusted=True, options=()):
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        config = state / "private.conf"
        config.write_text("MAX_ROOMS=12\nMAX_WORKERS=64\n" + settings)
        command = [binary, f"--state-dir={state}", f"--config={config}",
                   "--http-loopback", "--listen-port=0", "--advertise-host=localhost"]
        if trusted:
            command.append("--trusted-proxy-ip=127.0.0.1")
        with running([*command, *options]) as port:
            def request(path, source="127.0.0.2", token="", supplied_ip=None):
                headers = {"X-Real-IP": source if supplied_ip is None else supplied_ip}
                if token:
                    headers["Authorization"] = "Bearer " + token
                origin = "127.0.0.1" if trusted else source
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5,
                                                   source_address=(origin, 0))
                try:
                    conn.request("POST", path, body=b"", headers=headers)
                    reply = conn.getresponse()
                    return reply.status, reply.read().decode("ascii")
                finally:
                    conn.close()
            yield state, state / "signaling.conf", request


OPEN, RENEW, END = "/assist/open-lease", "/assist/renew", "/assist/end"


def verify_modes(binary):
    with broker(binary) as (_, _, request):
        assert request(OPEN)[0] == 403  # Private deployments remain closed.
    with broker(binary, "ALLOW_GUEST_HOSTS=true\n", options=("--guest-hosts=false",)) as (_, _, request):
        assert request(OPEN)[0] == 403  # Explicit arguments override the file.
    with broker(binary, "ALLOW_GUEST_HOSTS=false\n", options=("--guest-hosts=true",)) as (_, _, request):
        status, lease = request(OPEN)
        assert status == 200 and len(lease) == 43
        assert request(END, token=lease)[0] == 200
    with broker(binary, options=("--allow-anonymous-hosts",)) as (_, _, request):
        assert request(OPEN)[0] == 200  # Existing test/deployment switch works.
    print("PASS guest opt-in, explicit override and legacy anonymous mode", flush=True)


def verify_shared_ip(binary, trusted):
    with broker(binary, "ALLOW_GUEST_HOSTS=true\nMAX_GUEST_ROOMS_PER_SOURCE=2\n",
                trusted=trusted, options=("--max-rooms=4",)) as (state, profile, request):
        first, second = "127.0.0.2", "127.0.0.3"
        leases = []
        for source in (first, "::ffff:" + first if trusted else first, second):
            status, token = request(OPEN, source)
            assert status == 200, status
            leases.append(token)
        assert request(OPEN, first, supplied_ip=first if trusted else second)[0] == 429
        grant_id, grant = issue(state, profile, "managed")
        status, managed = request(OPEN, first, secret(grant))
        assert status == 200  # A guest quota does not block a managed Host.
        leases.append(managed)
        revoke(state, grant_id)
        assert request(OPEN, first, secret(grant))[0] == 403
        assert request(OPEN, second, "invalid")[0] == 403
        assert request(OPEN, second)[0] == 503  # Global capacity still applies.
        for token in leases:
            assert request(RENEW, first, token)[0] == 200
        assert request(END, first, leases.pop(0))[0] == 200
        status, replacement = request(OPEN, first)
        assert status == 200  # Ending releases the per-source slot immediately.
        leases.append(replacement)
        for token in leases:
            assert request(END, first, token)[0] == 200
            assert request(RENEW, first, token)[0] == 401
    print("PASS guest source quota, managed grants, revocation, capacity and cleanup via",
          "trusted proxy (including mapped IPv4)" if trusted else "socket peer (spoofed headers ignored)", flush=True)


def verify_rate(binary):
    with broker(binary, "ALLOW_GUEST_HOSTS=true\nGUEST_OPENS_PER_MINUTE=2\n") as (state, profile, request):
        for _ in range(2):
            status, lease = request(OPEN)
            assert status == 200
            assert request(END, token=lease)[0] == 200
        assert request(OPEN)[0] == 429
        assert request(OPEN, "127.0.0.3")[0] == 200
        _, grant = issue(state, profile, "managed")
        status, lease = request(OPEN, token=secret(grant))
        assert status == 200
        assert request(RENEW, token=lease)[0] == 200
        assert request(END, token=lease)[0] == 200
    print("PASS guest creation frequency isolated by source; managed/renew/end remain usable", flush=True)


def verify_race(binary):
    with broker(binary, "ALLOW_GUEST_HOSTS=true\nGUEST_OPENS_PER_MINUTE=100\n") as (_, _, request):
        with ThreadPoolExecutor(max_workers=8) as pool:
            results = list(pool.map(lambda _: request(OPEN), range(8)))
        assert sorted(status for status, _ in results) == [200, 200] + [429] * 6, results
        for status, token in results:
            if status == 200:
                assert request(END, token=token)[0] == 200
    print("PASS parallel guest requests cannot overbook their source", flush=True)


def verify_expiry(binary):
    with broker(binary, "ALLOW_GUEST_HOSTS=true\nMAX_GUEST_ROOMS_PER_SOURCE=1\n") as (_, _, request):
        status, lease = request(OPEN)
        assert status == 200 and request(OPEN)[0] == 429
        time.sleep(31)  # Production lease duration is 30 seconds.
        assert request(RENEW, token=lease)[0] == 401
        assert request(OPEN)[0] == 200
    print("PASS abandoned guest lease expires and releases its source slot", flush=True)


def verify_invalid(binary):
    with TemporaryDirectory() as tmp:
        state = Path(tmp)
        config = state / "private.conf"
        for settings in ("ALLOW_GUEST_HOSTS=yes", "GUEST_OPENS_PER_MINUTE=0",
                         "MAX_GUEST_ROOMS_PER_SOURCE=-1"):
            config.write_text(settings + "\n")
            proc = subprocess.run([binary, f"--state-dir={state}", f"--config={config}",
                                   "--http-loopback", "--listen-port=0", "--advertise-host=localhost"],
                                  capture_output=True, timeout=10)
            assert proc.returncode and b"READY" not in proc.stdout
    print("PASS invalid guest configuration rejected", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    # Keep developer environment values from changing this isolated policy.
    for key in ("ALLOW_GUEST_HOSTS", "GUEST_OPENS_PER_MINUTE", "MAX_GUEST_ROOMS_PER_SOURCE"):
        os.environ.pop(key, None)
    verify_modes(binary)
    verify_shared_ip(binary, False)
    verify_shared_ip(binary, True)
    verify_rate(binary)
    verify_race(binary)
    verify_invalid(binary)
    verify_expiry(binary)
