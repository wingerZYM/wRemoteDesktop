"""Exercise the Linux broker's ICE URLs, admission gate and role-bound credentials."""
import argparse
import base64
import hashlib
import hmac
import http.client
import os
from pathlib import Path
import re
import secrets
import subprocess
from tempfile import TemporaryDirectory
import time

from verify_host_admission import issue, secret, service


def verify(binary, protoc, source):
    key = secrets.token_hex(32)
    os.environ["RD_TURN_SECRET"] = key
    urls = ["stun:relay.example.test:3478", "turn:relay.example.test:3478?transport=udp",
            "turn:relay.example.test:3478?transport=tcp", "turns:relay.example.test:443?transport=tcp"]
    def proto(message, file, flag, data):
        folder = source / "remoting/proto" / ("ftl/v1" if file == "ftl_messages" else "remoting/v1")
        result = subprocess.run([protoc, "-I", folder, f"--{flag}={message}", file + ".proto"],
                                input=data, stdout=subprocess.PIPE, check=True)
        return result.stdout

    for flags, expected, cap in [
        (["--turn-urls=" + ",".join(urls + [urls[-1]])], urls, 12000),
        (["--turn-urls=" + urls[-1], "--turn-max-rate-kbps=2100"], [urls[-1]], 2100),
        (["--turn-endpoint=127.0.0.1:3478"],
         ["stun:127.0.0.1:3478", "turn:127.0.0.1:3478?transport=udp"], 12000),
    ]:
        with service(binary, "--http-loopback", "--advertise-host=qa.test", "--advertise-port=443",
                     "--relay-only", *flags) as (state, profile, port):
            def post(path, token="", body=b"", status=200):
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    conn.request("POST", path, body, {"Authorization": "Bearer " + token} if token else {})
                    result = conn.getresponse()
                    assert result.status == status, (path, result.status, status)
                    return result.read()
                finally:
                    conn.close()
            _, file = issue(state, profile, "qa")
            host = post("/assist/open-lease", secret(file)).decode()
            sign_in = "/v1/registration:signingaia"
            ice = "/v1/networktraversal:geticeconfig"
            reg = proto("remoting.ftl.SignInGaiaResponse", "ftl_messages", "decode", post(sign_in, host))
            rid = re.search(rb'registration_id: "([A-Za-z0-9_-]+)"', reg)[1]
            register = proto("remoting.apis.v1.RegisterSupportHostRequest", "remote_support_host_messages",
                             "encode", b'public_key:"fixture" tachyon_id:"host@remote-desktop.invalid/chromoting_ftl_' + rid + b'"')
            reply = proto("remoting.apis.v1.RegisterSupportHostResponse", "remote_support_host_messages",
                          "decode", post("/v1/remotesupport:registersupporthost", host, register))
            code = re.search(rb'support_id: "(\d{7})"', reply)[1] + b"12345"
            post("/assist/publish", host, code)
            post(ice, host, status=403)
            viewer = post("/assist/claim", body=code).decode()
            post(ice, viewer, status=403)
            post(sign_in, viewer)
            identities = []
            for token, role in ((host, "host"), (viewer, "viewer")):
                assert post("/assist/ice-policy", token) == b"relay"
                result = proto("remoting.apis.v1.GetIceConfigResponse", "network_traversal_messages",
                               "decode", post(ice, token)).decode()
                assert re.findall(r'urls: "([^"]+)"', result) == expected
                assert re.findall(r"max_rate_kbps: (\d+)", result) == [str(cap)]
                username, = re.findall(r'username: "([^"]+)"', result)
                credential, = re.findall(r'credential: "([^"]+)"', result)
                expiry, identity = username.split(":")
                assert 3500 <= int(expiry) - time.time() <= 3601 and identity.endswith("-" + role)
                assert hmac.compare_digest(base64.b64decode(credential), hmac.digest(key.encode(), username.encode(), hashlib.sha1))
                identities.append(identity.rsplit("-", 1)[0])
            assert identities[0] == identities[1]
            post("/assist/end", host)
            post(ice, viewer, status=401)
    with TemporaryDirectory() as temp:
        for value in ("", "0", "-1", "1.5", "100001"):
            rc = subprocess.run([binary, "--port=0", f"--state-dir={temp}",
                                 "--turn-max-rate-kbps=" + value], capture_output=True, timeout=4)
            assert rc.returncode and b"Expected --turn-max-rate-kbps" in rc.stderr, value
        for value in ("", "stun:qa.test", "turns:qa.test:443?transport=udp",
                      "turn:user@qa.test", "turn:qa.test:65536", "turn:qa.test:0",
                      "turn:224.0.0.1", "turn:[ff02::1]", "turn:[::ffff:224.0.0.1]",
                      "turn:qa.test:443/path", "turn:qa.test#fragment", "turn:qa.test,"):
            rc = subprocess.run([binary, "--port=0", f"--state-dir={temp}", "--turn-urls=" + value],
                                capture_output=True, timeout=4)
            assert rc.returncode and b"Invalid --turn-urls" in rc.stderr, value
        rc = subprocess.run([binary, "--port=0", f"--state-dir={temp}", "--turn-endpoint=127.0.0.1:3478",
                             "--turn-urls=" + urls[-1]], capture_output=True, timeout=4)
        assert rc.returncode and b"Choose either" in rc.stderr
    print("PASS domain UDP/TCP/TLS, TLS-only and legacy lists, per-role HMAC/expiry, claim/revocation and invalid URLs")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("signaling", "protoc", "source"):
        parser.add_argument("--" + arg, type=Path, required=True)
    args = parser.parse_args()
    verify(args.signaling, args.protoc, args.source)
