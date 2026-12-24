"""Disposable Linux TURN/TLS fixture for verify_relay_video."""
import os
from pathlib import Path
import re
import shlex
import socket
import subprocess
import sys


def isolate(ip):
    # Run before Xvfb, which itself re-execs the test inside a private D-Bus.
    current = os.readlink("/proc/self/ns/net")
    parent = os.environ.get("WRD_TLS_PARENT_NET")
    if not parent:
        os.environ["WRD_TLS_PARENT_NET"] = current
        os.execvp("unshare", ["unshare", "--user", "--map-root-user", "--net",
                              "sh", "-ec", 'ip link set lo up; ip link add wrd0 type dummy; '
                              'ip addr add "$1/24" dev wrd0; ip link set wrd0 up; shift; exec "$@"',
                              "wrd-tls", str(ip), sys.executable, "-Bu", *sys.argv])
    if current == parent or {name for _, name in socket.if_nameindex()} != {"lo", "wrd0"}:
        raise RuntimeError("Requires a private network namespace with only lo and wrd0")


def build_launcher(directory):
    flags = subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "nss", "libseccomp"], text=True)
    subprocess.run(["cc", "-O2", "-Wall", "-Werror", Path(__file__).with_name("relay_tls_client.c"),
                    "-o", directory / "client", *shlex.split(flags)], check=True)


def configure(state, ip):
    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=state, check=True, stdout=subprocess.DEVNULL)

    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1", "-out", "ca.pem",
            "-keyout", "ca.key", "-subj", "/CN=wrd-test", "-addext", "basicConstraints=critical,CA:TRUE")
    openssl("req", "-new", "-newkey", "rsa:2048", "-nodes", "-out", "leaf.csr",
            "-keyout", "leaf.key", "-subj", "/CN=wrd-test.invalid")
    (state / "extensions").write_text("basicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n"
                                      f"subjectAltName=IP:{ip}\n")
    openssl("x509", "-req", "-in", "leaf.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
            "-CAcreateserial", "-days", "1", "-extfile", "extensions", "-out", "leaf.pem")
    return f"no-udp\ntls-listening-port=443\ncert={state}/leaf.pem\npkey={state}/leaf.key"


def client_ports(state, ip, host_pid):
    # Verify live sockets owned by the two exec'd clients, not coturn's listener.
    output = subprocess.check_output(
        ["ss", "-Hntp", "state", "established", "dst", f"{ip}:443"], text=True)
    owners = {int(pid) for pid in re.findall(r"\bpid=(\d+),", output)}
    pids = [int((home / ".pki/client.pid").read_text()) for home in (state, state / "peer")]
    if pids[0] != host_pid or len(set(pids)) != 2 or not set(pids) <= owners:
        raise RuntimeError("Missing established client connection to TURN/TLS port 443")
    return dict(host=443, viewer=443)
