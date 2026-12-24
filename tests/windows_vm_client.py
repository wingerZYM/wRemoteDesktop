"""Stage a verified Windows client as data for an already pinned VM runner.

The unprivileged operator supplies a package and independent build receipts.
The worker receives only a digest. It never opens the ZIP or runs its contents
on the hypervisor. Leave the slot in place until both guests acknowledge it.
"""
from contextlib import contextmanager
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import re
import stat
import zipfile

LIMIT = 128 * 1024 * 1024


@dataclass(frozen=True)
class Client:
    archive: Path
    package_sha256: str
    exe_sha256: str

    def read(self, version, baseline):
        if (not re.fullmatch(r"\d+\.\d+\.\d+", version) or
                not re.fullmatch(r"[1-9]\d{1,3}", str(baseline)) or
                self.archive.name != f"wRD-{version}-{baseline}-win-x64.zip"):
            raise ValueError("wrong package identity")
        if not all(re.fullmatch(r"[a-f0-9]{64}", s) for s in
                   (self.package_sha256, self.exe_sha256)):
            raise ValueError("invalid build receipt")
        with self.archive.open("rb") as f:
            digest = sha256()
            for chunk in iter(lambda: f.read(1024 * 1024), b""):
                digest.update(chunk)
            if digest.hexdigest() != self.package_sha256:
                raise ValueError("wrong archive")
            with zipfile.ZipFile(f) as package:
                if sorted(package.namelist()) != ["LICENSE", "wRemoteDesktop.exe"]:
                    raise ValueError("unexpected package entries")
                item = package.getinfo("wRemoteDesktop.exe")
                if (not 0 < item.file_size <= LIMIT or
                        stat.S_ISLNK(item.external_attr >> 16)):
                    raise ValueError("invalid executable entry")
                data = package.read(item)
        if not data.startswith(b"MZ") or sha256(data).hexdigest() != self.exe_sha256:
            raise ValueError("client does not match build")
        return data


@contextmanager
def stage(directory, client, version, baseline):
    """Refuse a busy slot. Never replace or delete an unrelated file."""
    data = client.read(version, baseline)
    slot = Path(directory) / "client.bin"
    with slot.open("xb") as f:
        f.write(data)
    try:
        if sha256(slot.read_bytes()).hexdigest() != client.exe_sha256:
            raise ValueError("staging failed")
        yield client.exe_sha256.encode("ascii")
    finally:
        if not slot.is_symlink() and slot.is_file() and (
                sha256(slot.read_bytes()).hexdigest() == client.exe_sha256):
            slot.unlink()
