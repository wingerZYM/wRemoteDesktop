"""Verify that a full invitation and a support code both reach native consent."""
import argparse
from pathlib import Path
from tempfile import TemporaryDirectory

from signaling_fixture import broker
from verify_apps import DEFAULT_BIN, user, verify


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=DEFAULT_BIN)
    args = parser.parse_args()
    bin_dir = args.bin.resolve()
    user.SetProcessDPIAware()
    with TemporaryDirectory() as tmp, broker(bin_dir, Path(tmp)) as profile:
        for full_invitation in (False, True):
            verify(bin_dir, profile, share=False, full_invitation=full_invitation)
