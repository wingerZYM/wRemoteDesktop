"""Check redistribution texts and the signed resources in actual client archives."""

import argparse
import hashlib
from pathlib import Path
import plistlib
import tarfile
import zipfile


def verify(src, archive, read, is_mac):
    files = {
        "LICENSE": (src / "remote_desktop/LICENSE").read_bytes(),
        "RUST_LIBRARY_NOTICES.html": (
            src / "third_party/rust-toolchain/share/doc/rustc/COPYRIGHT-library.html").read_bytes(),
        "THIRD_PARTY_NOTICES.txt": read("THIRD_PARTY_NOTICES.txt"),
    }
    notices = files["THIRD_PARTY_NOTICES.txt"].decode("utf-8")
    common = ("LICENSE", "third_party/openh264/src/LICENSE", "third_party/icu/LICENSE",
                 "third_party/webrtc/LICENSE", "third_party/webrtc/PATENTS",
                 "third_party/libaom/source/libaom/PATENTS", "third_party/libyuv/LICENSE",
                 "third_party/dav1d/LICENSE", "third_party/boringssl/src/LICENSE",
                 "third_party/ffmpeg/COPYING.LGPLv2.1", "third_party/skia/LICENSE",
                 "base/third_party/nspr/LICENSE")
    platform_texts = ()
    if archive.suffix == ".zip":
        platform_texts = ("net/third_party/mozilla_win/LICENSE",)
    elif not is_mac:
        platform_texts = ("net/third_party/mozilla_security_manager/LICENSE",
                          "third_party/wayland-protocols/kde/src/COPYING.LIB")
    for path in (*common, *platform_texts):
        expected = (src / path).read_text(encoding="utf-8-sig")
        if not expected.strip() or f"\n{path}\n\n{expected}" not in notices:
            raise ValueError(f"{archive}: missing text from {path}")
    for name, data in files.items():
        if not data or read(name) != data:
            raise ValueError(f"{archive}: incorrect {name}")
    if is_mac:
        for role in ("wRDHost", "wRDViewer"):
            contents = role + ".app/Contents/"
            seal = plistlib.loads(read(contents + "_CodeSignature/CodeResources"))["files2"]
            for name, data in files.items():
                resource = "Resources/" + name
                if (read(contents + resource) != data or
                        seal[resource]["hash2"] != hashlib.sha256(data).digest()):
                    raise ValueError(f"{archive}: unsigned or mismatched {role} {name}")
    print(f"Verified {archive.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-root", required=True, type=Path)
    parser.add_argument("archives", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.archives:
        if path.suffix == ".zip":
            with zipfile.ZipFile(path) as package:
                verify(args.src_root, path, package.read, False)
        else:
            with tarfile.open(path, "r:gz") as package:
                is_mac = "-mac-" in path.name or "wRDHost.app" in package.getnames()
                verify(args.src_root, path, lambda name: package.extractfile(name).read(), is_mac)


if __name__ == "__main__":
    main()
