"""Owned Chromium output directories. Packages and test reports live elsewhere."""
import contextlib
import json
import os
from pathlib import Path
import shutil


PROFILES = ("dev", "test", "release")
MARKER = ".wrd-cache.json"


def root(src, profile):
    return src / "out" / ("wrd-" + profile)


def overlaps(a, b):
    return a == b or a in b.parents or b in a.parents


def layout(src, profile, custom, dist):
    managed = root(src, profile)
    path = custom.resolve() if custom else managed
    for name in PROFILES:
        fixed = root(src, name)
        if fixed != fixed.resolve() or fixed.is_symlink() or fixed.is_mount():
            raise ValueError(f"Linked cache path: {fixed}")
        if overlaps(path, fixed) and (path != managed or custom is not None):
            raise ValueError(f"Use --profile {name} for {fixed}")
        if dist and overlaps(dist, fixed):
            raise ValueError(f"Archive directory overlaps cache: {fixed}")
    if dist and overlaps(path, dist):
        raise ValueError("Keep archives outside the build root")
    return path


@contextlib.contextmanager
def lock(directory):
    # Keep the lock outside the tree being removed. Never unlink a live lock file.
    directory.parent.mkdir(parents=True, exist_ok=True)
    path = directory.with_name("." + directory.name + ".lock")
    if path.is_symlink():
        raise ValueError(f"Linked cache lock: {path}")
    with path.open("a+b") as stream:
        try:
            if os.name == "nt":
                import msvcrt
                stream.seek(0)
                msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            raise ValueError(f"Cache in use: {directory}") from exc
        yield


def check(src, profile, target, major, *, create):
    directory = root(src, profile) / target
    if directory.resolve() != directory or directory.is_symlink() or directory.is_mount():
        raise ValueError(f"Invalid cache directory: {directory}")
    marker = directory / MARKER
    identity = dict(schema=1, src=str(src), profile=profile, target=target, chromium=major)
    if directory.exists():
        if marker.is_symlink() or not marker.is_file():
            raise ValueError(f"Unmanaged directory: {directory}")
        saved = json.loads(marker.read_text(encoding="utf-8"))
        if not create and isinstance(saved, dict):
            # A Chromium upgrade must not strand the previous version's cache.
            if str(saved.get("chromium", "")).isdigit():
                saved["chromium"] = major
        if saved != identity:
            raise ValueError(f"Cache identity mismatch: {directory}")
    elif create:
        directory.mkdir(parents=True)
        marker.write_text(json.dumps(identity) + "\n", encoding="utf-8")
    return directory


def cache_users(*binaries):
    """Lock each managed cache once, even when both test peers use it."""
    return sorted({p.resolve().parent for p in binaries if p and (p / MARKER).is_file()})


def inspect(directory):
    size = 0

    def fail(error):
        raise error

    for folder, dirs, files in os.walk(directory, onerror=fail):
        subdirs = set(dirs)
        for name in dirs + files:
            path = Path(folder) / name
            if (name in (".git", "SHA256SUMS", "SHA256SUMS.txt", "BUILD_INFO.json",
                         "RESULTS.md", "evidence", "summary.json", ".ninja_lock")
                    or name.endswith((".tar.gz", ".tgz", ".jsonl"))
                    or (name.endswith(".zip") and not name.endswith("_templates.zip"))
                    or path.is_symlink() or getattr(path, "is_junction", lambda: False)()
                    or (name in subdirs and path.is_mount())):
                raise ValueError(f"Refusing to remove protected or linked content: {path}")
            if name not in subdirs:
                size += path.stat().st_size
    return size


def clean(src, profile, targets, major, apply):
    directory = layout(src, profile, None, None)
    if not directory.exists():
        print(f"No cache: {directory}")
        return
    with lock(directory):
        # Check the entire selection before deleting the first target.
        plan = []
        for target in targets:
            path = check(src, profile, target, major, create=False)
            if path.exists():
                plan.append((path, inspect(path)))
        for path, size in plan:
            print("Remove" if apply else "Would remove", path, f"({size} bytes)")
            if apply:
                shutil.rmtree(path)
        if not plan:
            print(f"No matching cache: {directory}")
        if apply and not any(directory.iterdir()):
            directory.rmdir()
