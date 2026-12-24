"""Offline regression for the unprivileged package handoff."""
from dataclasses import replace
from hashlib import sha256
from pathlib import Path
import tempfile
import unittest
import zipfile

from windows_vm_client import Client, stage


class ClientSlotTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.slot = self.root / "client.bin"

    def package(self, data, extra=None):
        path = self.root / "wRD-2.3.9-159-win-x64.zip"
        with zipfile.ZipFile(path, "w") as z:
            z.writestr("wRemoteDesktop.exe", data)
            z.writestr("LICENSE", "test")
            if extra:
                z.writestr(extra, "test")
        return Client(path, sha256(path.read_bytes()).hexdigest(), sha256(data).hexdigest())

    def test_successive_builds(self):
        for data in (b"MZfirst", b"MZsecond"):
            client = self.package(data)
            with stage(self.root, client, "2.3.9", 159) as receipt:
                self.assertEqual(receipt, sha256(data).hexdigest().encode("ascii"))
                self.assertEqual(self.slot.read_bytes(), data)
                with self.assertRaises(FileExistsError):
                    with stage(self.root, client, "2.3.9", 159):
                        self.fail()
            self.assertFalse(self.slot.exists())

    def test_rejected_inputs(self):
        client = self.package(b"MZclient")
        for entry, version, baseline in (
                (client, "2.3.8", 159), (client, "2.3.9", 138),
                (replace(client, package_sha256="0" * 64), "2.3.9", 159),
                (replace(client, exe_sha256="0" * 64), "2.3.9", 159),
                (replace(client, exe_sha256="invalid"), "2.3.9", 159)):
            with self.assertRaises(ValueError):
                entry.read(version, baseline)
        with self.assertRaises(ValueError):
            self.package(b"MZ", "../other").read("2.3.9", 159)
        with self.assertRaises(ValueError):
            self.package(b"not an executable").read("2.3.9", 159)
        self.assertFalse(self.slot.exists())

    def test_failure_cleanup(self):
        client = self.package(b"MZclient")
        with self.assertRaises(TimeoutError):
            with stage(self.root, client, "2.3.9", 159):
                raise TimeoutError()
        self.assertFalse(self.slot.exists())
        with stage(self.root, client, "2.3.9", 159):
            self.slot.write_bytes(b"unrelated")
        self.assertEqual(self.slot.read_bytes(), b"unrelated")


if __name__ == "__main__":
    unittest.main()
