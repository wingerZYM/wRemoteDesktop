"""Check Linux signaling log configuration and rotation with a live room."""
import argparse
from contextlib import contextmanager
import http.client
import os
import re
from pathlib import Path
import secrets
import selectors
import signal
import subprocess
from tempfile import TemporaryDirectory
import time


@contextmanager
def service(binary, state, env, *options):
    proc = subprocess.Popen([binary, f"--state-dir={state}", "--http-loopback",
                             "--advertise-host=localhost", "--listen-port=0", *options],
                            env=env, stdout=subprocess.PIPE)
    try:
        with selectors.DefaultSelector() as poll:
            poll.register(proc.stdout, selectors.EVENT_READ)
            assert poll.select(10), "service startup timed out"
            ready = proc.stdout.readline().split()
        assert ready[:2] == [b"READY", b"TCP"], ready
        yield proc, int(ready[2].rstrip(b"."))
    finally:
        proc.terminate()
        proc.wait(timeout=10)
        proc.stdout.close()


def post(port, path, token="", body=b""):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        headers = {"Authorization": "Bearer " + token} if token else {}
        conn.request("POST", path, body=body, headers=headers)
        response = conn.getresponse()
        return response.status, response.read().decode("ascii")
    finally:
        conn.close()


def last_stats(text):
    rows = [line.split("SIGNALING_STATS ", 1)[1] for line in text.splitlines()
            if "SIGNALING_STATS " in line]
    return dict((key, int(value)) for key, value in re.findall(r"(\w+)=(\d+)", rows[-1]))


def verify_idle(binary, state):
    log = state / "idle.log"
    with service(binary, state, os.environ.copy(), f"--log-file={log}", "--log-level=info"):
        deadline = time.monotonic() + 67
        while "SIGNALING_STATS " not in log.read_text():
            if time.monotonic() >= deadline:
                raise RuntimeError("idle service did not emit a periodic capacity snapshot")
            time.sleep(.2)
        sample = last_stats(log.read_text())
        assert sample["rooms"] == sample["active_rooms"] == sample["workers"] == 0
    print("PASS periodic idle snapshot without requests")


def verify(binary, state):
    log = state / "signal.log"
    archive = state / "signal.log.1"
    log.write_text("existing log entry\n")
    env = os.environ.copy()
    for key in ("LOG_FILE", "LOG_LEVEL", "MAX_ROOMS", "MAX_WORKERS", "OPENS_PER_MINUTE",
                "CLAIM_MISSES_PER_MINUTE"):
        env.pop(key, None)
    env.update(WRD_SIGNALING_LOG_FILE=str(log), WRD_SIGNALING_LOG_LEVEL="info")
    with service(binary, state, env, "--allow-anonymous-hosts") as (proc, port):
        status, lease = post(port, "/assist/open-lease")
        assert status == 200 and lease
        log.rename(archive)
        log.touch(mode=0o600)
        proc.send_signal(signal.SIGHUP)
        deadline = time.monotonic() + 5
        while "SIGNALING_LOG_REOPENED" not in log.read_text():
            assert proc.poll() is None and time.monotonic() < deadline
            time.sleep(.02)
        assert post(port, "/assist/renew", lease)[0] == 200
        assert post(port, "/assist/end", lease)[0] == 200
    old, new = archive.read_text(), log.read_text()
    assert old.startswith("existing log entry\n")
    assert "SIGNALING_STARTED" in old and "ROOM_OPENED" in old and "ROOM_CLOSED" not in old
    assert "ROOM_CLOSED" in new and "SIGNALING_STOPPED" in new and "ROOM_OPENED" not in new
    assert lease not in old + new

    private = state / "etc"
    private.mkdir()
    config = private / "signaling.conf"
    debug = state / "debug.log"
    config.write_text(f"# development settings\n LOG_FILE = {debug}\nLOG_LEVEL=debug\n"
                      "MAX_ROOMS=1\nMAX_WORKERS=8\nOPENS_PER_MINUTE=5\n"
                      "CLAIM_MISSES_PER_MINUTE=3\n")
    secret = secrets.token_hex(32)
    env.update(LOG_LEVEL="error", MAX_ROOMS="2")
    with service(binary, state, env, f"--config={config}", "--max-workers=9",
                 "--allow-anonymous-hosts") as (_, port):
        status, token = post(port, "/assist/open-lease")
        assert status == 200
        assert post(port, "/assist/open-lease")[0] == 503
        assert post(port, "/assist/renew", token)[0] == 200
        assert post(port, "/assist/end", token)[0] == 200
        for _ in range(3):
            assert post(port, "/assist/claim")[0] == 404
        assert post(port, "/assist/claim")[0] == 429
        post(port, "/private/" + secret, secret, secret.encode())
    diagnostic = debug.read_text()
    assert "SIGNALING_LIMITS max_rooms=1 max_workers=9 opens_per_minute=5 claim_misses_per_minute=3" in diagnostic
    assert "SIGNALING_REQUEST endpoint=/assist/open-lease status=503" in diagnostic
    assert "endpoint=unknown status=" in diagnostic and "read_dispatch_ms=" in diagnostic
    assert last_stats(diagnostic) == dict(rooms=0, active_rooms=0, max_rooms=1, workers=0,
                                          max_workers=9, opened=1, claimed=0, denied_403=0,
                                          limited_429=1, capacity_503=1, dropped_workers=0)
    assert secret not in diagnostic and token not in diagnostic
    assert log.read_text() == new and "SIGNALING_REQUEST" not in new

    override = state / "override.log"
    with service(binary, state, env, f"--config={config}", f"--log-file={override}",
                 "--log-level=info") as (_, port):
        assert post(port, "/assist/probe")[0] == 200
        assert post(port, "/assist/open-lease", secret)[0] == 403
    assert last_stats(override.read_text())["denied_403"] == 1
    assert last_stats(override.read_text())["opened"] == 0
    assert debug.read_text() == diagnostic
    assert "SIGNALING_STARTED" in override.read_text() and "SIGNALING_REQUEST" not in override.read_text()

    for data in ("UNKNOWN=1", "LOG_LEVEL=debug\nLOG_LEVEL=info", "MAX_WORKERS=4"):
        config.write_text(data)
        invalid = subprocess.run([binary, f"--state-dir={state}", f"--config={config}"],
                                 env=env, capture_output=True, timeout=5)
        assert invalid.returncode != 0 and not invalid.stdout
    profile_path = state / "signaling.conf"
    profile_path.write_text("LOG_LEVEL=info\n")
    invalid = subprocess.run([binary, f"--state-dir={state}", f"--config={profile_path}"],
                             env=env, capture_output=True, timeout=5)
    assert invalid.returncode != 0 and profile_path.read_text() == "LOG_LEVEL=info\n"
    assert log.read_text().startswith(new)
    before_warning = log.read_text()
    del env["LOG_LEVEL"], env["MAX_ROOMS"]

    warning = state / "warning.log"
    secret = secrets.token_hex(32)
    with service(binary, state, env, f"--log-file={warning}", "--log-level=warning") as (_, port):
        for _ in range(3):
            assert post(port, "/assist/open-lease", secret)[0] == 403
    text = warning.read_text()
    assert text.count("HOST_ADMISSION_DENIED") == 1
    assert "SIGNALING_STARTED" not in text and secret not in text and log.read_text() == before_warning
    for flags in (["--log-level=typo"], ["--log-file=relative"], [f"--log-file={state}"]):
        failure = subprocess.run([binary, *flags], env=env, capture_output=True, timeout=5)
        assert failure.returncode != 0 and failure.stderr and not failure.stdout, flags
    error_log = state / "error.log"
    with service(binary, state, env, f"--log-file={error_log}", "--log-level=error") as (_, port):
        assert post(port, "/assist/open-lease")[0] == 403
    assert not error_log.read_text()
    failure = subprocess.run([binary, f"--log-file={error_log}", "--log-level=error",
                              "--listen-port=invalid"], env=env, capture_output=True, timeout=5)
    assert failure.returncode and "Invalid listening port" in error_log.read_text()
    print("PASS config and overrides, capacity, debug request redaction, severity, append and live SIGHUP")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--wait-idle", action="store_true")
    args = parser.parse_args()
    with TemporaryDirectory() as directory:
        verify(args.binary.resolve(strict=True), Path(directory))
        if args.wait_idle:
            verify_idle(args.binary.resolve(strict=True), Path(directory))
