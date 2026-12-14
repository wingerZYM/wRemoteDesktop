"""Verify a deployed DNS ingress with the release Host and Viewer on Windows."""
import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from signaling_fixture import windows_client, bad_profile, post
from verify_signaling import host, rejected


def reject_host(bin_dir, profile, expected):
    run = subprocess.run([windows_client(bin_dir, "host"), "--role=host", "--desktop-session",
                          f"--signaling-config={profile}"], input=b"", capture_output=True,
                         timeout=25)
    assert run.returncode != 0 and run.stdout.strip() == expected.encode(), run.stdout


def verify(bin_dir, profile, wrong_name):
    # The alias/IP must reach the same TLS leaf without appearing in its SAN.
    version, host_name, port, pin = profile.read_text().strip().split("|")
    assert version in ("RDS1", "RDS2") and host_name != wrong_name
    with TemporaryDirectory() as temp:
        trusted = Path(temp) / "signaling.conf"
        trusted.write_bytes(profile.read_bytes())
        wrong = Path(temp) / "wrong-name.conf"
        wrong.write_text("|".join((version, wrong_name, port, pin)), encoding="ascii")
        with host(bin_dir, trusted) as (_, code):
            for config, reason in ((wrong, "CERT_INVALID"), (bad_profile(trusted), "PIN_MISMATCH")):
                reject_host(bin_dir, config, reason)
                rejected(bin_dir, config, code, reason)
            # A successful claim by the correct name proves the invalid probes
            # did not transmit/consume the support code.
            assert post(trusted, "/assist/claim", code)[0] == 200
        rejected(bin_dir, trusted, code, "CODE_UNAVAILABLE")
    print("PASS DNS registration, invalid SAN / invalid pin rejected by both apps, code revocation")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument("--wrong-name", required=True)
    args = parser.parse_args()
    verify(args.bin.resolve(), args.config.resolve(strict=True), args.wrong_name)
