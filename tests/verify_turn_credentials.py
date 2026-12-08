"""Check TURN REST credentials using an isolated broker and the real proto schema."""
import argparse
import base64
import hashlib
import hmac
import os
from pathlib import Path
import re
import secrets
import subprocess
import time
from tempfile import TemporaryDirectory

from signaling_fixture import broker, post
from verify_signaling import host


ROOT = Path(__file__).resolve().parents[2]
ICE = "/v1/networktraversal:geticeconfig"


def verify(bin_dir, protoc):
    endpoint = "127.0.0.1:3478"
    secret = secrets.token_hex(32)
    env = dict(os.environ, RD_TURN_SECRET=secret)
    with TemporaryDirectory() as tmp, broker(
        bin_dir, Path(tmp), options=["--relay-only", f"--turn-endpoint={endpoint}"], env=env
    ) as profile:
        assert post(profile, ICE)[0] == 401
        with host(bin_dir, profile) as (_, code):
            status, token = post(profile, "/assist/claim", code)
            assert status == 200
            token = token.decode("ascii")
            assert post(profile, "/assist/ice-policy", token=token) == (200, b"relay")
            assert post(profile, ICE, token=token)[0] == 403
            assert post(profile, "/v1/registration:signingaia", token=token)[0] == 200
            status, payload = post(profile, ICE, token=token)
            assert status == 200
            proto = ROOT / "remoting/proto/remoting/v1"
            config = subprocess.run(
                [protoc, f"--proto_path={proto}", "--decode=remoting.apis.v1.GetIceConfigResponse",
                 "network_traversal_messages.proto"], input=payload, capture_output=True, check=True
            ).stdout.decode()
            assert f'urls: "turn:{endpoint}?transport=udp"' in config
            assert f'urls: "stun:{endpoint}"' in config
            username = re.search(r'username: "([^"]+)"', config).group(1)
            expiry, identity = username.split(":")
            assert 3500 <= int(expiry) - time.time() <= 3601 and identity.endswith("-viewer")
            expected = base64.b64encode(hmac.digest(secret.encode(), username.encode(), hashlib.sha1))
            password = re.search(r'credential: "([^"]+)"', config).group(1).encode()
            assert hmac.compare_digest(password, expected)
        assert post(profile, ICE, token=token)[0] == 401
    print("PASS bound TURN URI, relay policy, signed expiring credential, unauthorized/revoked rejection")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=ROOT / "out/remote_desktop/standalone")
    parser.add_argument("--protoc", type=Path, default=ROOT / "out/remote_desktop/protoc.exe")
    args = parser.parse_args()
    verify(args.bin.resolve(), args.protoc.resolve())
