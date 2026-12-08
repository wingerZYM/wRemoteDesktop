"""Issue or revoke one wRD Host registration credential on the signaling server."""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import re
import secrets
import time


def write_new(path, contents):
    fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    try:
        with os.fdopen(fd, "w", encoding="ascii", newline="\n") as f:
            f.write(contents)
    except BaseException:
        path.unlink()
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--grants-dir", required=True, type=Path)
    sub = parser.add_subparsers(dest="action", required=True)
    issue = sub.add_parser("issue")
    issue.add_argument("--profile", required=True, help="exact RDS1 or RDS2 service profile")
    issue.add_argument("--ttl-seconds", required=True, type=int)
    issue.add_argument("--out", required=True, type=Path, help="new private file to deliver to the Host")
    revoke = sub.add_parser("revoke")
    revoke.add_argument("id", help="non-secret grant ID printed when issued")
    args = parser.parse_args()
    if args.action == "revoke":
        if not re.fullmatch(r"g-[A-Za-z0-9_-]{43}", args.id):
            parser.error("invalid grant ID")
        (args.grants_dir / args.id).unlink()
        return

    if not re.fullmatch(r"RDS(?:1\|[A-Za-z0-9.,-]+\|[0-9]+\|[A-Za-z0-9_-]{43}|2\|[A-Za-z0-9.,-]+\|[0-9]+\|pki)", args.profile):
        parser.error("expected a single service profile without a session code")
    expires = int(time.time()) + args.ttl_seconds
    if args.ttl_seconds < 1 or expires >= 2**63:
        parser.error("expected a positive lifetime within the Unix timestamp range")
    args.grants_dir.mkdir(mode=0o700, parents=True, exist_ok=True)
    token = secrets.token_hex(32)
    grant_id = base64.urlsafe_b64encode(hashlib.sha256(token.encode("ascii")).digest()).decode("ascii").rstrip("=")
    record = args.grants_dir / ("g-" + grant_id)
    # An incomplete delivery must never leave a usable server-side grant.
    write_new(record, f"{expires}\n")
    try:
        write_new(args.out, f"{args.profile}\n{token}\n")
    except BaseException:
        record.unlink()
        raise
    print(record.name)


if __name__ == "__main__":
    main()
