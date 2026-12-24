"""One local authorization per fixed, isolated test. No remote command channel."""
import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time


# Share the fixed limits with offline review without importing desktop APIs.
WINDOWS_TASKS = {"windows-settings": 120, "windows-guards": 60}
LINUX_TASKS = {"files": 180, "renew": 2100, "expire": 2400}
UPLOAD_TASKS = {"file-protocol": 120}


class Refused(RuntimeError):
    pass


def require(condition, code):
    if not condition:
        raise Refused(code)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def arguments(tasks, programs):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--authorize", choices=tasks, required=True,
                        help="Authorize this single isolated exercise on this machine")
    parser.add_argument("--output", type=Path, required=True, help="New assisted JSONL report")
    for name in programs:
        parser.add_argument("--" + name, type=Path, required=True)
        parser.add_argument("--" + name + "-sha256", required=True,
                            help="Expected executable SHA-256 from reviewed build records")
    return parser.parse_args()


class Run:
    def __init__(self, args, stream, seconds, *, window=None):
        self.task = args.authorize
        self.stop = Path(str(args.output.absolute()) + ".stop")
        self.stream = stream
        self.start = time.monotonic()
        now = time.time()
        self.not_before, end = window or (0, now + seconds)
        self.wall_deadline = min(now + seconds, end)
        self.deadline = self.start + (self.wall_deadline - now)
        self.step = "authorization"
        self.active = True
        self.paths = {}
        self.hashes = {}

    def check(self):
        require(self.active, "authorization-ended")
        require(not os.path.lexists(self.stop), "local-stop")
        require(time.monotonic() < self.deadline
                and self.not_before <= time.time() < self.wall_deadline, "expired")

    def log(self, event, **data):
        record = dict(source="assisted", task=self.task, event=event, step=self.step,
                      elapsed_ms=round(1000 * (time.monotonic() - self.start)), **data)
        print(json.dumps(record, allow_nan=False), file=self.stream, flush=True)

    def stage(self, args, root, programs):
        self.check()
        for role, name in programs.items():
            original = getattr(args, role)
            expected = getattr(args, role + "_sha256")
            require(original.name == name and not original.is_symlink() and original.is_file()
                    and digest(original) == expected, "unexpected-" + role)
            folder = root / role
            folder.mkdir()
            dest = folder / name
            shutil.copyfile(original, dest)
            dest.chmod(0o500)
            require(digest(dest) == expected, "copy-mismatch")
            self.paths[role] = dest
            self.hashes[role] = expected
        self.check()
        now = datetime.now(timezone.utc).isoformat()
        end = datetime.fromtimestamp(self.wall_deadline, timezone.utc).isoformat()
        if self.not_before:
            # A pair still needs a separate role confirmation at this console.
            self.log("prepared", programs=self.hashes, prepared_at=now, expires_at=end)
        else:
            self.log("authorized", programs=self.hashes, authorized_at=now, expires_at=end,
                     manual_steps=1)


@contextmanager
def authorized(args, tasks, programs, *, window=None):
    require(__debug__ and args.authorize in tasks, "authorization-required")
    with args.output.open("x", encoding="utf-8") as stream:
        run = Run(args, stream, tasks[args.authorize], window=window)
        root = None
        try:
            with tempfile.TemporaryDirectory(prefix="wrd-assisted-") as temp:
                root = Path(temp).resolve()
                run.stage(args, root, programs)
                end = datetime.fromtimestamp(run.wall_deadline, timezone.utc).isoformat()
                print(f"Prepared {run.task} until {end} in {root}. "
                      f"Stop with Ctrl+C or create {run.stop}.", file=sys.stderr, flush=True)
                yield run, root
                run.check()
            require(not root.exists(), "cleanup")
            run.check()
            run.log("complete", cleaned=True)
        except BaseException as exc:
            reason = str(exc) if isinstance(exc, Refused) else type(exc).__name__
            run.log("stopped", reason=reason, cleaned=root is not None and not root.exists())
            raise
        finally:
            run.active = False


def main(exercise, tasks, programs, *, prepare=None):
    args = arguments(tasks, programs)
    try:
        if prepare:
            prepare()
        with authorized(args, tasks, programs) as (run, root):
            exercise(run, root)
    except (Exception, KeyboardInterrupt) as exc:
        reason = str(exc) if isinstance(exc, Refused) else type(exc).__name__
        sys.exit("Assisted test stopped: " + reason)
