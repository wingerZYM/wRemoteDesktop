"""Probe HTTPS and the product's TURN/TLS socket on the same IPv4 endpoint."""
import argparse
from contextlib import closing
import http.client
import socket
import ssl
import subprocess
from pathlib import Path


def check_https(args, ip, alpn):
    context = ssl.create_default_context(cafile=args.ca)
    if alpn:
        context.set_alpn_protocols(alpn)
    requests = [("POST", "/assist/probe")]
    if args.download_path:
        requests.append(("HEAD", args.download_path))
    for method, path in requests:
        with socket.create_connection((ip, args.port), timeout=10) as tcp:
            with closing(http.client.HTTPSConnection(args.name, args.port)) as conn:
                conn.sock = context.wrap_socket(tcp, server_hostname=args.name)
                conn.request(method, path)
                with conn.getresponse() as response:
                    if response.status != 200 or (method == "POST" and response.read() != b"RD"):
                        raise RuntimeError(f"Unexpected HTTPS response to {method} {path}: {response.status}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probes", type=Path, nargs="+", help="turn_socket_probe from each baseline")
    parser.add_argument("--name", default="wrd.alundra.uk")
    parser.add_argument("--ip", help="connect to this IPv4 address while verifying --name")
    parser.add_argument("--port", type=int, default=443)
    parser.add_argument("--ca", help="optional HTTPS test CA; the product probe uses its own trust store")
    parser.add_argument("--download-path", help="also check this HTTPS download with HEAD")
    args = parser.parse_args()
    ip = args.ip or socket.gethostbyname(args.name)
    check_https(args, ip, ["http/1.1"])
    check_https(args, ip, [])
    print("PASS HTTPS with and without ALPN", flush=True)
    for probe in args.probes:
        subprocess.run([probe.resolve(), "--tls", f"--name={args.name}",
                        f"--ip={ip}", f"--port={args.port}"], check=True, timeout=20)
        print(f"PASS TURN/TLS on the same endpoint ({probe})", flush=True)


if __name__ == "__main__":
    main()
