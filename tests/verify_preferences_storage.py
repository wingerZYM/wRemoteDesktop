"""Exercise two Linux Release settings editors in disposable XDG directories."""
import argparse
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import resource
import select
import subprocess
import tempfile


ORIGINAL = b'{"schemaVersion":1,"privacy":{"textClipboard":"receive","fileTransfer":false}}'


@contextmanager
def fixture():
    with tempfile.TemporaryDirectory(prefix="wrd-prefs-") as name:
        root = Path(name).resolve()
        (root / "wrd-editor-fixture").touch()
        directory = root / "wRD"
        directory.mkdir(mode=0o700)
        path = directory / "settings.json"
        path.write_bytes(ORIGINAL)
        yield path


def reply(process):
    if not select.select([process.stdout], [], [], 10)[0]:
        raise TimeoutError("Settings editor stopped responding")
    line = process.stdout.readline().strip()
    if not line:
        raise RuntimeError(f"Editor exited without a result ({process.poll()})")
    return line


@contextmanager
def editor(binary, path, option="--short", *, deny_rename=False, restricted=False):
    root = path.parent.parent
    command = [binary, option]
    if deny_rename:
        # Fail only the first ReplaceFile in this peer. The same draft can retry.
        command = ["strace", "-qq", "-o", root / "trace", "-e", "trace=rename",
                   "-e", "inject=rename:error=EACCES:when=1", *command]
    env = dict(os.environ, HOME=str(root), XDG_CONFIG_HOME=str(root))
    with subprocess.Popen(command, cwd=root, env=env, text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as process:
        try:
            assert reply(process) == ("restricted" if restricted else "ready")
            yield process
        finally:
            process.stdin.close()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                raise
        assert process.returncode == 0


def request(process):
    process.stdin.write("save\n")
    process.stdin.flush()


def save(process, expected):
    request(process)
    actual = reply(process)
    assert actual == expected, (actual, expected)


def check_files(path, expected=None, minutes=15):
    assert {p.name for p in path.parent.iterdir()} == {"settings.json", "settings.lock"}
    if expected is not None:
        assert path.read_bytes() == expected
        return
    data = json.loads(path.read_bytes())
    assert data["privacy"] == {"textClipboard": "receive", "fileTransfer": False}
    assert data["host"]["reminderMinutes"] == minutes
    return data


def failures(binary):
    for fault in ("readonly", "short-write", "rename", "sharing"):
        with fixture() as path, editor(binary, path, deny_rename=fault == "rename") as peer:
            if fault == "readonly":
                path.parent.chmod(0o555)
                try:
                    save(peer, "io")
                finally:
                    path.parent.chmod(0o700)
            elif fault == "short-write":
                limits = resource.prlimit(peer.pid, resource.RLIMIT_FSIZE)
                resource.prlimit(peer.pid, resource.RLIMIT_FSIZE, (24, limits[1]))
                try:
                    save(peer, "io")
                finally:
                    resource.prlimit(peer.pid, resource.RLIMIT_FSIZE, limits)
            elif fault == "rename":
                save(peer, "io")
                trace = (path.parent.parent / "trace").read_text()
                assert "settings.json" in trace and "EACCES" in trace and "INJECTED" in trace
            else:
                with (path.parent / "settings.lock").open() as lock:
                    fcntl.flock(lock, fcntl.LOCK_SH)
                    save(peer, "busy")
            check_files(path, ORIGINAL)
            save(peer, "saved")
            check_files(path)
        print("PASS", fault, "and retry")
    for name, content, error in (
            ("truncated", b'{"schemaVersion":', "invalid"),
            ("bad-type", b'{"schemaVersion":1,"privacy":{"fileTransfer":"true"}}', "invalid"),
            ("newer", b'{"schemaVersion":2}', "invalid"),
            ("oversize", ORIGINAL + b" " * 16384, "io")):
        with fixture() as path, editor(binary, path) as peer:
            path.write_bytes(content)
            save(peer, error)
            with editor(binary, path, restricted=True):
                check_files(path, content)
            path.write_bytes(ORIGINAL)
            save(peer, "saved")
            check_files(path)
        print("PASS", name, "restricted on reopen and retry")


def writers(first, second, rounds):
    for option, expected in (("--short", "saved"), ("--long", "conflict"), ("--mute", "saved")):
        with fixture() as path, editor(first, path) as a, editor(second, path, option) as b:
            save(a, "saved")
            previous = path.read_bytes()
            save(b, expected)
            if expected == "conflict":
                check_files(path, previous)
            assert check_files(path)["viewer"]["playAudio"] == (option != "--mute")
        print("PASS ordered", option, expected)
    for option in ("--mute", "--long"):
        retries = 0
        for _ in range(rounds):
            with fixture() as path, editor(first, path) as a, editor(second, path, option) as b:
                request(a)
                request(b)
                results = [reply(a), reply(b)]
                assert "saved" in results, results
                if "busy" in results:
                    retries += 1
                    index = results.index("busy")
                    retry = (a, b)[index]
                    request(retry)
                    results[index] = reply(retry)
                if option == "--mute":
                    assert results == ["saved", "saved"], results
                    assert check_files(path)["viewer"]["playAudio"] is False
                else:
                    assert sorted(results) == ["conflict", "saved"], results
                    minutes = 15 if results[0] == "saved" else 60
                    check_files(path, minutes=minutes)
        print("PASS concurrent", option, rounds, "busy retries", retries)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--peer-bin", type=Path, required=True)
    parser.add_argument("--rounds", type=int, default=20)
    args = parser.parse_args()
    if os.geteuid() == 0 or args.rounds < 1 or not __debug__:
        parser.error("Use an unprivileged account, positive rounds and enabled assertions")
    a, b = (folder.resolve() / "preferences_editor_peer" for folder in (args.bin, args.peer_bin))
    for first, second in ((a, b), (b, a)):
        print("Testing", first)
        failures(first)
        writers(first, second, args.rounds)


if __name__ == "__main__":
    main()
