"""Check redistribution texts and the signed resources in actual client archives."""

import argparse
from pathlib import Path
import re
import zlib
import tarfile
import zipfile


def verify(src, archive, read, is_mac, build):
    embedded = None
    payloads = []
    if build:
        generated = (build / "gen/remote_desktop/app/support/notices.cc").read_text()
        documents = {}
        for index, values in re.findall(r"const unsigned char kNotice(\d+)\[\] = \{(.*?)\};", generated, re.S):
            data = bytes(int(n) for n in re.findall(r"\d+", values))
            documents[int(index)] = zlib.decompress(data)
            payloads.append(data)
        if set(documents) != {0, 1, 2, 3}:
            raise ValueError("Incomplete embedded notice data")
        embedded = dict(zip(("LICENSE", "THIRD_PARTY_NOTICES.txt", "RUST_LIBRARY_NOTICES.html"), [documents[i] for i in range(3)]))
    notice_read = (lambda name: embedded[name]) if embedded else read
    files = {
        "LICENSE": (src / "remote_desktop/LICENSE").read_bytes(),
        "RUST_LIBRARY_NOTICES.html": (
            src / "third_party/rust-toolchain/share/doc/rustc/COPYRIGHT-library.html").read_bytes(),
        "THIRD_PARTY_NOTICES.txt": notice_read("THIRD_PARTY_NOTICES.txt"),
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
        kde_root = "third_party/wayland-protocols/kde/"
        kde = next(kde_root + suffix for suffix in
                   ("src/COPYING.LIB", "COPYING.LIB", "src/LICENSES/MIT.txt", "LICENSES/MIT.txt")
                   if (src / kde_root / suffix).is_file())
        platform_texts = ("net/third_party/mozilla_security_manager/LICENSE", kde)
    for path in (*common, *platform_texts):
        expected = (src / path).read_text(encoding="utf-8-sig")
        if not expected.strip() or f"\n{path}\n\n{expected}" not in notices:
            raise ValueError(f"{archive}: missing text from {path}")
    for name, data in files.items():
        if not data or notice_read(name) != data:
            raise ValueError(f"{archive}: incorrect {name}")
    if read("LICENSE") != files["LICENSE"]:
        raise ValueError("Missing package LICENSE")
    if embedded:
        roles = ("wRemoteDesktop",)
        if archive.suffix == ".zip":
            with zipfile.ZipFile(archive) as zip_file:
                if "wRemoteDesktop.exe" not in zip_file.namelist():
                    roles = ("wRDHost", "wRDViewer")
        for role in roles:
            name = role + ".app/Contents/MacOS/" + role if is_mac else role + (".exe" if archive.suffix == ".zip" else "")
            binary = read(name)
            if any(data not in binary for data in payloads):
                raise ValueError(f"{archive}: {role} is missing embedded notices from this build")
    print(f"Verified {archive.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-root", required=True, type=Path)
    parser.add_argument("--build-dir", type=Path, help="Matching GN output for embedded-notice packages")
    parser.add_argument("archives", nargs="+", type=Path)
    args = parser.parse_args()
    for path in args.archives:
        if path.suffix == ".zip":
            with zipfile.ZipFile(path) as package:
                verify(args.src_root, path, package.read, False, args.build_dir)
        else:
            with tarfile.open(path, "r:gz") as package:
                roots = {name.split("/")[0] for name in package.getnames()}
                is_mac = "-mac-" in path.name or "wRemoteDesktop.app" in roots
                if is_mac and roots != {"wRemoteDesktop.app", "LICENSE"}:
                    raise ValueError(f"{path}: unexpected Mac archive layout")
                if is_mac:
                    for asset in ("assist.icns", "chromoting128.png", "zh-CN.pak"):
                        if not package.getmember("wRemoteDesktop.app/Contents/Resources/" + asset).size:
                            raise ValueError(f"{path}: empty resource {asset}")
                verify(args.src_root, path, lambda name: package.extractfile(name).read(), is_mac, args.build_dir)


if __name__ == "__main__":
    main()
