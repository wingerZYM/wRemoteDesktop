"""Exercise concurrent transfer and chat, or drive Windows and WSL peers."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess
import tempfile

from run_gtests import CHAT, FILES


def transfer(first, second, wsl, reverse, case):
    with tempfile.TemporaryDirectory() as temp:
        wire = Path(temp).resolve()
        local = [first, "--wire=" + str(wire)]
        if wsl:
            mounted = "/mnt/" + wire.drive[0].lower() + wire.as_posix()[2:]
            remote = ["wsl.exe", "--exec", second, "--wire=" + mounted]
        else:
            remote = [second, "--wire=" + str(wire)]
        (remote if reverse else local).append("--send")
        peers = []
        try:
            for command in (local, remote):
                peers.append(subprocess.Popen([*command, "--case=" + case], stdout=subprocess.DEVNULL))
            for peer in peers:
                if peer.wait(timeout=35):
                    raise RuntimeError(f"{case} failed on endpoint {peers.index(peer)}")
        finally:
            for peer in peers:
                if peer.poll() is None:
                    peer.kill()
                peer.wait()


def run(first, second, wsl, rounds):
    def check(reverse, case):
        try:
            transfer(first, second, wsl, reverse, case)
        except Exception:
            print(json.dumps(dict(event="failed", case=case, sender=int(reverse))), flush=True)
            raise

    if wsl:
        for reverse in (False, True):
            for case in (*FILES, *CHAT):
                check(reverse, case)
                print(json.dumps(dict(event="passed", case=case, sender=int(reverse))), flush=True)
    # Independent ordered pipes. This tests concurrent protocol handlers,
    # not two streams sharing a real WebRTC connection.
    with ThreadPoolExecutor(max_workers=2) as pool:
        for n in range(rounds):
            reverse = bool(n % 2)
            file_case = FILES[(n // 2) % len(FILES)]
            chat_case = CHAT[(n // 2) % len(CHAT)]
            file = pool.submit(check, reverse, file_case)
            message = pool.submit(check, not reverse, chat_case)
            file.result()
            message.result()
            print(json.dumps(dict(event="concurrent", round=n + 1, sender=int(reverse),
                                  file=file_case, chat=chat_case)), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--win-peer", type=Path, help="Run on Windows with the second peer in WSL")
    group.add_argument("--local-peer", type=Path, help="Both peers run on Linux")
    parser.add_argument("--linux-peer", required=True)
    parser.add_argument("--concurrent-rounds", type=int, default=0)
    args = parser.parse_args()
    if args.concurrent_rounds < 0:
        parser.error("Negative round count")
    if args.local_peer and not args.concurrent_rounds:
        parser.error("Use run_gtests.py --suite peers for the serial Linux matrix")
    run((args.win_peer or args.local_peer).resolve(strict=True), args.linux_peer,
        args.win_peer is not None, args.concurrent_rounds)
