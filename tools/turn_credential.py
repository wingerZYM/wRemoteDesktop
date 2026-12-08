"""Rotate a short-lived TURN REST credential, sealed for one probe node."""
import argparse
import base64
import hashlib
import hmac
import json
import os
from pathlib import Path
import subprocess
from tempfile import NamedTemporaryFile
import time


def rsa(encrypt, key, data):
    mode = ["-encrypt", "-pubin"] if encrypt else ["-decrypt"]
    return subprocess.run(["openssl", "pkeyutl", *mode, "-inkey", str(key),
        "-pkeyopt", "rsa_padding_mode:oaep", "-pkeyopt", "rsa_oaep_md:sha256",
        "-pkeyopt", "rsa_mgf1_md:sha256"], input=data, capture_output=True,
        timeout=5, check=True).stdout


def issue(config, public_key, output):
    secrets = [line.partition("=")[2].strip() for line in config.read_text().splitlines()
               if line.strip().startswith("static-auth-secret=")]
    if len(secrets) != 1 or not secrets[0]:
        raise ValueError("expected one configured TURN signing secret")
    username = f"{int(time.time()) + 180}:wrd-monitor"
    password = base64.b64encode(hmac.digest(secrets[0].encode(), username.encode(),
                                            hashlib.sha1)).decode()
    sealed = rsa(True, public_key, json.dumps([username, password]).encode())
    with NamedTemporaryFile(dir=output.parent, delete=False) as f:
        path = Path(f.name)
        try:
            f.write(sealed)
            f.flush()
            os.fchmod(f.fileno(), 0o644)  # Only ciphertext is shared with nginx.
            os.replace(path, output)
        finally:
            path.unlink(missing_ok=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("config", type=Path)
    parser.add_argument("public_key", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    issue(args.config, args.public_key, args.output)
