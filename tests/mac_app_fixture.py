"""Stage one signed app in an isolated temporary directory on the test Mac."""
from contextlib import contextmanager
from pathlib import PurePosixPath
import shlex
import subprocess


@contextmanager
def staged_mac_app(args):
    ssh = ["ssh", "-T", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=yes",
           "-o", "ConnectTimeout=10", "--", args.mac]
    if args.wsl_distro:
        ssh = ["wsl.exe", "-d", args.wsl_distro, "--exec", *ssh]
    temp = subprocess.check_output([*ssh, "mktemp -d -t wrd-session"], timeout=20).decode().strip()
    path = PurePosixPath(temp)
    if not path.is_absolute() or not path.name.startswith("wrd-session"):
        raise RuntimeError("Unexpected Mac temporary directory")
    work = shlex.quote(temp)
    app = "wRemoteDesktop.app"

    def command(shell):
        return [*ssh, f"cd {work} && {shell}"]

    try:
        with args.package.open("rb") as archive:
            subprocess.run(command(f"tar -xzf - {app} && codesign --verify --deep --strict {app}"),
                           stdin=archive, timeout=90, check=True)
        yield command, f"./{app}/Contents/MacOS/wRemoteDesktop"
    finally:
        subprocess.run([*ssh, f"rm -rf -- {work}"], check=True, timeout=25)
