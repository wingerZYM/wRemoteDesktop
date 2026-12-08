"""Exercise the WSL batch signing gate with real Host and Viewer bundles."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-root", type=Path)
    parser.add_argument("--build-root", type=Path)
    parser.add_argument("--mac-toolchain-args", type=Path)
    parser.add_argument("-j", "--jobs", type=int)
    args = parser.parse_args()
    builder = Path(__file__).resolve().parents[1] / "tools/build.py"
    command = [sys.executable, builder]
    for key, value in vars(args).items():
        if value is not None:
            command.extend(["--" + key.replace("_", "-"), str(value)])
    signer = shutil.which("rcodesign")
    if not signer:
        parser.error("rcodesign is required")

    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        dist = work / "dist"
        command.extend(["--dist-dir", dist, "--platform", "mac-arm64"])
        subprocess.run(command, check=True)
        published, = dist.iterdir()
        previous = published.read_bytes()

        trace = work / "attempts"
        wrapper = work / "rcodesign"
        wrapper.write_text("""#!/bin/sh
if [ "$1" = sign ]; then
    for app in "$@"; do :; done
    echo "$app" >> "$WRD_SIGN_TRACE"
    case "$app" in */mac-x64/wRDViewer.app) exit 73 ;; esac
fi
exec "$WRD_REAL_SIGNER" "$@"
""")
        wrapper.chmod(0o755)
        env = dict(os.environ, WRD_REAL_SIGNER=signer, WRD_SIGN_TRACE=str(trace),
                   PATH=str(work) + os.pathsep + os.environ["PATH"])
        result = subprocess.run([*command, "mac-x64"], env=env)
        expected = [f"{target}/{role}.app" for target in ("mac-arm64", "mac-x64")
                    for role in ("wRDHost", "wRDViewer")]
        attempted = ["/".join(Path(line).parts[-2:]) for line in trace.read_text().splitlines()]
        if result.returncode == 0 or attempted != expected:
            sys.exit(f"Expected a signing failure on the final Viewer, observed {attempted}")
        if list(dist.iterdir()) != [published] or published.read_bytes() != previous:
            sys.exit("Signing failure changed the published archives")
        print("Signing failure stopped the batch and preserved the previous archive.")


if __name__ == "__main__":
    main()
