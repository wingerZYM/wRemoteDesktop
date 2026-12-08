"""Pair the native Windows and Linux transfer engines using ordered packet files."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def run(win_peer, linux_peer):
    for linux_sends in (True, False):
        for case in ("success", "empty", "reject", "cancel-send", "cancel-receive", "disconnect", "collision"):
            with tempfile.TemporaryDirectory() as temp:
                wire = Path(temp).resolve()
                mounted = "/mnt/" + wire.drive[0].lower() + wire.as_posix()[2:]
                win = [str(win_peer), "--wire=" + str(wire), "--case=" + case]
                linux = ["wsl.exe", "--exec", linux_peer, "--wire=" + mounted, "--case=" + case]
                (linux if linux_sends else win).append("--send")
                peers = []
                try:
                    for command in (win, linux):
                        peers.append(subprocess.Popen(command))
                    for peer in peers:
                        if peer.wait(timeout=35):
                            raise RuntimeError(f"{case} failed: {peer.args[0]}")
                finally:
                    for peer in peers:
                        if peer.poll() is None:
                            peer.kill()
                        peer.wait()
                print("PASS", "Linux -> Windows" if linux_sends else "Windows -> Linux",
                      case, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--win-peer", required=True, type=Path)
    parser.add_argument("--linux-peer", required=True)
    args = parser.parse_args()
    run(args.win_peer.resolve(strict=True), args.linux_peer)
