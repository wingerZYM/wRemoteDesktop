"""Exercise the build entry point without a Chromium compilation."""
from contextlib import redirect_stdout
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import build
import build_cache as cache


class BuildCacheTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.src = Path(temp.name).resolve()
        self.repo = self.src / "remote_desktop"
        (self.repo / "tools").mkdir(parents=True)
        (self.src / "chrome").mkdir()
        (self.src / ".gn").touch()
        (self.src / "chrome/VERSION").write_text("MAJOR=159")
        (self.repo / "VERSION").write_text("MAJOR=2\nMINOR=3\nPATCH=9")
        (self.repo / "LICENSE").write_text("fixture")
        self.out = self.src / "out"

    def invoke(self, *args):
        argv = ["build.py", "--src-root", str(self.src), *map(str, args)]
        with mock.patch.object(build, "__file__", str(self.repo / "tools/build.py")), \
                mock.patch.object(sys, "argv", argv), redirect_stdout(io.StringIO()) as log:
            build.main()
        return log.getvalue()

    def test_profiles_and_release_reuse(self):
        compiled = []
        def fake(src, output, target, options):
            compiled.append(output)
            (output / "wRemoteDesktop.exe").write_bytes(b"fixture")
            return "gn", "ninja"
        with mock.patch.object(build, "compile_clients", fake):
            self.invoke("--profile", "release", "--platform", "win-x64",
                        "--dist-dir", self.src / "rc1")
            with mock.patch.object(build.os, "link", side_effect=OSError("no hard links")):
                self.invoke("--profile", "release", "--platform", "win-x64",
                            "--dist-dir", self.src / "rc2")
            with self.assertRaisesRegex(ValueError, "replace"):
                self.invoke("--profile", "release", "--platform", "win-x64",
                            "--dist-dir", self.src / "rc1")
            self.invoke("--platform", "win-x64")
            self.invoke("--profile", "test", "--platform", "win-x64")
        self.assertEqual(compiled, [self.out / ("wrd-" + p) / "win-x64"
                                    for p in ["release", "release", "dev", "test"]])
        self.assertIn("Would remove", self.invoke("--profile", "release", "--clean"))
        self.assertTrue(compiled[0].exists())
        self.invoke("--profile", "release", "--clean", "--apply")
        self.assertFalse(compiled[0].exists())
        self.assertTrue(all(p.exists() for p in compiled[2:]))
        for batch in ("rc1", "rc2"):
            self.assertEqual(len(list((self.src / batch).glob("*.zip"))), 1)

    def test_dev_cannot_overwrite_finalized_directory(self):
        archive = self.src / "archive"
        archive.mkdir()
        (archive / "SHA256SUMS").touch()
        with mock.patch.object(build, "compile_clients") as compile_test:
            with self.assertRaisesRegex(ValueError, "finalized"):
                self.invoke("--platform", "win-x64", "--dist-dir", archive)
            compile_test.assert_not_called()

    def test_cleanup_preflights_every_platform(self):
        first = cache.check(self.src, "test", "win-x64", "159", create=True)
        other = cache.check(self.src, "test", "linux-x64", "159", create=True)
        extra = other / "SHA256SUMS"
        extra.touch()
        with self.assertRaisesRegex(ValueError, "protected"):
            self.invoke("--profile", "test", "--clean", "--apply")
        self.assertTrue(first.exists())
        extra.unlink()
        self.invoke("--profile", "test", "--clean", "--apply", "--platform", "win-x64")
        self.assertFalse(first.exists())
        self.assertTrue(other.exists())
        (other / cache.MARKER).unlink()
        with self.assertRaisesRegex(ValueError, "Unmanaged"):
            self.invoke("--profile", "test", "--clean", "--apply")

    def test_lock_and_identity(self):
        p = cache.check(self.src, "dev", "win-x64", "159", create=True)
        self.assertEqual(cache.cache_users(p, p), [p.parent])
        with cache.lock(p.parent), self.assertRaisesRegex(ValueError, "in use"):
            self.invoke("--clean", "--apply")
        with self.assertRaisesRegex(ValueError, "identity"):
            cache.check(self.src, "dev", "win-x64", "138", create=True)
        (p / cache.MARKER).write_text("{}")
        with self.assertRaisesRegex(ValueError, "identity"):
            self.invoke("--clean", "--apply")

    def test_link_and_archive_guards(self):
        p = cache.check(self.src, "dev", "win-x64", "159", create=True)
        with self.assertRaisesRegex(ValueError, "overlaps"):
            cache.layout(self.src, "release", None, p / "dist")
        with self.assertRaisesRegex(ValueError, "profile"):
            cache.layout(self.src, "dev", self.out / "wrd-test", None)
        try:
            (p / "linked").symlink_to(self.repo, target_is_directory=True)
        except OSError:
            self.skipTest("directory symlinks unavailable")
        with self.assertRaisesRegex(ValueError, "linked"):
            self.invoke("--clean", "--apply")
        (p.parent / "mac-x64").symlink_to(self.repo, target_is_directory=True)
        with self.assertRaisesRegex(ValueError, "Invalid"):
            self.invoke("--clean", "--apply", "--platform", "mac-x64")
        self.assertTrue((self.repo / "LICENSE").is_file())

    def test_unmanaged_custom_build_root(self):
        custom = self.src / "custom"
        custom.mkdir()
        with mock.patch.object(build, "compile_clients") as compile_test:
            self.invoke("--platform", "win-x64", "--profile", "test", "--build-root", custom)
        self.assertEqual(compile_test.call_args.args[1], custom / "win-x64")
        self.invoke("--profile", "test", "--clean", "--apply")
        self.assertTrue(custom.exists())
        self.assertFalse((self.repo / "out/dist").exists())


if __name__ == "__main__":
    unittest.main()
