"""Exercise registration, single-use codes and revocation with the release EXEs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path
import queue
import re
import subprocess
from tempfile import TemporaryDirectory
import threading
import time

from signaling_fixture import windows_client, bad_profile, broker, post


@contextmanager
def host(bin_dir, profile, allow_expiry=False):
    p = subprocess.Popen([windows_client(bin_dir, "host"), "--role=host", "--desktop-session",
                          f"--signaling-config={profile}"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    lines = queue.Queue()
    def drain():
        for line in p.stdout:
            lines.put(line.decode("ascii").strip())
        lines.put("EOF")
    threading.Thread(target=drain, daemon=True).start()
    try:
        ready = lines.get(timeout=30)
        if not re.fullmatch(r"READY [0-9]{12}", ready):
            raise RuntimeError("Host registration failed: " + ready.split(" ")[0])
        yield p, ready[6:]
    finally:
        closing = p.poll() is None
        p.stdin.close()
        if closing and not allow_expiry:
            try:
                while (event := lines.get(timeout=6)) != "REVOKED":
                    if event == "EOF":
                        raise RuntimeError("Host exited without broker revocation")
            except queue.Empty as error:
                p.kill()
                p.wait()
                raise RuntimeError("Host did not revoke its registration") from error
        try:
            p.wait(timeout=15)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
        p.stdout.close()


def rejected(bin_dir, profile, code, expected):
    result = subprocess.run([windows_client(bin_dir, "viewer"), "--role=viewer", "--desktop-session",
                             f"--signaling-config={profile}"], input=(code + "\n").encode(),
                            capture_output=True, timeout=25)
    assert result.returncode == 2 and result.stdout.strip() == expected.encode(), (result.returncode, result.stdout)


def verify_registrations(bin_dir, profile):
    with host(bin_dir, profile) as (_, first), host(bin_dir, profile) as (_, second):
        assert first != second
        rejected(bin_dir, bad_profile(profile), first, "PIN_MISMATCH")
        rejected(bin_dir, profile, "000000000000", "CODE_UNAVAILABLE")
        with ThreadPoolExecutor(2) as pool:
            results = list(pool.map(lambda _: post(profile, "/assist/claim", first), range(2)))
        assert sorted(status for status, _ in results) == [200, 404]
        token = next(response.decode() for status, response in results if status == 200)
        assert post(profile, "/assist/renew", token=token)[0] == 403
        assert post(profile, "/assist/end", token=token)[0] != 200
        assert post(profile, "/v1/networktraversal:geticeconfig", token=token)[0] == 403
    rejected(bin_dir, profile, first, "CODE_UNAVAILABLE")
    rejected(bin_dir, profile, second, "CODE_UNAVAILABLE")
    assert post(profile, "/v1/networktraversal:geticeconfig", token=token)[0] == 401
    with host(bin_dir, profile) as (_, live), host(bin_dir, profile) as (p, abandoned):
        p.kill()
        p.wait()
        # Leave the dead Host's code unclaimed until its 30-second lease expires.
        # The live Host must still be reachable after renewing across that boundary.
        time.sleep(31)
        rejected(bin_dir, profile, abandoned, "CODE_UNAVAILABLE")
        assert post(profile, "/assist/claim", live)[0] == 200
    with host(bin_dir, profile) as (_, unused):
        pass
    rejected(bin_dir, profile, unused, "CODE_UNAVAILABLE")
    print("PASS unknown code, concurrent single use, renewals, graceful revocation and crash expiry", flush=True)
    return first


def run(bin_dir, expiry):
    with TemporaryDirectory() as temp:
        state = Path(temp)
        with broker(bin_dir, state) as profile:
            if expiry:
                with host(bin_dir, profile, allow_expiry=True) as (_, code):
                    time.sleep(302)
                    rejected(bin_dir, profile, code, "CODE_UNAVAILABLE")
                print("PASS unclaimed code expired after five minutes", flush=True)
                return
            pin = profile.read_text().strip().split("|")[-1]
            first = verify_registrations(bin_dir, profile)
        with broker(bin_dir, state) as profile:
            assert profile.read_text().strip().split("|")[-1] == pin
            rejected(bin_dir, profile, first, "CODE_UNAVAILABLE")
            with host(bin_dir, profile):
                pass
            print("PASS persistent server identity and fresh registration after restart", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path(__file__).resolve().parents[2] / "out/remote_desktop")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--config", type=Path, help="Exercise a deployed server without restarting it")
    mode.add_argument("--expiry", action="store_true", help="Wait for the real five-minute lifetime")
    args = parser.parse_args()
    if args.config:
        with TemporaryDirectory() as tmp:
            profile = Path(tmp) / "signaling.conf"
            profile.write_bytes(args.config.read_bytes())
            verify_registrations(args.bin.resolve(), profile)
    else:
        run(args.bin.resolve(), args.expiry)
