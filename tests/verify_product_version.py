"""Check installed product versions against the one release version file."""
import argparse
from pathlib import Path
import plistlib
import subprocess
import sys
import tempfile


def product_version():
    source = Path(__file__).resolve().parents[1] / "VERSION"
    fields = dict(line.split("=") for line in source.read_text().splitlines())
    return ".".join(str(int(fields[key])) for key in ("MAJOR", "MINOR", "PATCH"))


def verify(bin_dir):
    version = product_version()
    roles = ["Host", "Viewer"]
    if sys.platform != "darwin":
        roles.append("Signaling")
    with tempfile.TemporaryDirectory() as temporary:
        for role in roles:
            name = "wRD" + role
            if sys.platform == "darwin":
                bundle = bin_dir / (name + ".app") / "Contents"
                binary = bundle / "MacOS" / name
                with (bundle / "Info.plist").open("rb") as stream:
                    info = plistlib.load(stream)
                assert info["CFBundleVersion"] == info["CFBundleShortVersionString"] == version
            else:
                binary = bin_dir / (name + ".exe" if sys.platform == "win32" else name)
            output = subprocess.check_output([binary, "--version"], cwd=temporary,
                                             text=True, timeout=10).strip()
            assert output == f"{name} {version}", repr(output)
            print(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, required=True)
    verify(parser.parse_args().bin.resolve(strict=True))
