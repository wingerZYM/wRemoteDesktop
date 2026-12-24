"""Check actual file bytes on two test-only endpoints with simulated dialogs and pipe."""
from contextlib import ExitStack
import hashlib
import os
import subprocess
import time

from assisted import UPLOAD_TASKS, main, require


PROGRAMS = {"sender": "upload_peer_test", "receiver": "upload_peer_test"}
# upload_peer_test writes four 32 KiB chunks and a short final chunk.
SAMPLE = bytes(range(256)) * 512 + bytes(range(17))
SAMPLE_SHA256 = hashlib.sha256(SAMPLE).hexdigest()


def check_pair(case, source, destination, approved):
    expected = f"{len(SAMPLE)} {SAMPLE_SHA256.upper()}"
    status = "UPLOAD_CANCELED" if case == "reject" else "UPLOAD_SENT"
    require(source.splitlines() == [status, "source " + expected], "source-mismatch")
    if case == "reject":
        require(not approved and destination.splitlines() == ["UPLOAD_CANCELED", "rejected"],
                "unexpected-save")
        return dict(saved=False)
    require(case == "success" and approved
            and destination.splitlines() == ["UPLOAD_SAVED", "saved " + expected], "destination-mismatch")
    return dict(saved=True, size=len(SAMPLE), sha256=SAMPLE_SHA256)


def stop(process):
    if process.poll() is None:
        process.kill()
    process.wait()
    process.stdout.close()


def exercise(run, root):
    env = dict(os.environ, TMPDIR=str(root), HOME=str(root), LC_ALL="C.UTF-8")
    for case in ("reject", "success"):
        run.step = case
        wire = root / case
        wire.mkdir(mode=0o700)
        replies = []
        with ExitStack() as stack:
            peers = []
            for role in PROGRAMS:
                run.check()
                command = [run.paths[role], "--case=" + case, "--wire=" + str(wire), "--report-digest"]
                if role == "sender":
                    command.append("--send")
                peer = subprocess.Popen(command, cwd=root, env=env, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
                stack.callback(stop, peer)
                peers.append(peer)
            end = time.monotonic() + 35
            for peer in peers:
                while peer.poll() is None:
                    run.check()
                    require(time.monotonic() < end, "peer-timeout")
                    time.sleep(.05)
                require(peer.returncode == 0, "peer-failed")
                replies.append(peer.stdout.read().decode("ascii"))
        result = check_pair(case, *replies, (wire / "approved").is_file())
        run.log("verified", transport="fixture", decision="fixture", **result)


if __name__ == "__main__":
    main(exercise, UPLOAD_TASKS, PROGRAMS)
