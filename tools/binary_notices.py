"""Collect redistribution notices from the Chromium checkout used by GN."""

from functools import lru_cache
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET


NOTICE_FILES = ("LICENSE", "THIRD_PARTY_NOTICES.txt", "RUST_LIBRARY_NOTICES.html")

# These GN targets forward to a dependency with its own Chromium metadata.
FORWARDED = {
    "third_party/crashpad/crashpad/third_party/lss": "third_party/lss",
    "third_party/crashpad/crashpad/third_party/zlib": "third_party/zlib",
}

# Nested source trees without a README.chromium in 159. Use the terms named
# by their source headers (the LLVM copy uses Apache-2.0 WITH LLVM-exception).
NESTED = {
    "third_party/skia/modules/skcms": ("skcms", "third_party/skia/LICENSE"),
    "third_party/angle/src/common/base": ("Chromium base helpers in ANGLE", "LICENSE"),
    "third_party/perfetto/protos/third_party/android":
        ("Android Open Source Project tracing protos", "third_party/perfetto/LICENSE"),
    "third_party/perfetto/protos/third_party/chromium":
        ("Chromium tracing protos", "LICENSE"),
    "third_party/rust-toolchain/lib/third_party/crubit":
        ("Crubit", "third_party/rust-toolchain/lib/third_party/crubit/LICENSE"),
    "third_party/swiftshader/third_party/llvm-10.0":
        ("LLVM in SwiftShader", "third_party/llvm-libc/src/LICENSE.TXT"),
    "third_party/swiftshader/third_party/marl":
        ("Marl", "third_party/swiftshader/third_party/marl/LICENSE"),
}

EXTRA_TEXTS = {
    "third_party/ffmpeg": "COPYING.LGPLv2.1",
    "third_party/libyuv": "PATENTS",
    "third_party/webrtc": "PATENTS",
    "third_party/wayland-protocols/kde": "src/LICENSES/MIT.txt",
}


def dependency_dirs(licenses, gn, src, build, roles):
    files = set()
    for role in roles:
        label = "//remote_desktop:" + role
        output = subprocess.check_output(
            [gn, "desc", build, label, "deps", "--all", "--as=buildfile",
             "--root-target=//remote_desktop", "--root-pattern=" + label],
            cwd=src, encoding="utf-8")
        paths = {Path(line) for line in output.splitlines() if line.strip()}
        if not paths or any(not p.is_absolute() or p.name != "BUILD.gn" for p in paths):
            raise ValueError(f"Missing or unexpected GN dependency list for {label}")
        files.update(paths)
    dirs = {Path(d) for d in licenses.GetThirdPartyDepsFromGNDepsOutput(
        str(src), [str(p) for p in files])}
    # The upstream matcher collapses unversioned Rust data targets into
    # third_party/rust. Their own directory carries the data license.
    if Path("third_party/rust") in dirs:
        dirs.remove(Path("third_party/rust"))
        dirs.update(p.parent.relative_to(src) for p in files
                    if p.parent.parent == src / "third_party/rust")
    # The unwinder may also come from the toolchain rather than a GN target.
    dirs.add(Path("third_party/libunwind"))
    return dirs


def source_notices(ninja, src, build, roles):
    # Some sources (e.g. Skia, NSPR and the OS-specific Mozilla certificate
    # code) are compiled by a target outside their own metadata directory.
    @lru_cache(maxsize=None)
    def metadata_dir(directory):
        if directory == src:
            return None
        if (directory / "README.chromium").is_file():
            return directory.relative_to(src)
        return metadata_dir(directory.parent)

    dirs = set()
    protocols = set()
    inputs = subprocess.check_output([ninja, "-C", build, "-t", "inputs", *roles],
                                     cwd=src, encoding="utf-8")
    for line in inputs.splitlines():
        path = Path(line.strip("\"'"))
        if "third_party" not in path.parts or path.suffix.lower() not in (
                ".c", ".cc", ".cpp", ".m", ".mm", ".h", ".s", ".asm", ".rs", ".xml"):
            continue
        path = Path(os.path.abspath(build / path))
        if path.is_relative_to(build) or not path.is_relative_to(src):
            continue
        directory = metadata_dir(path.parent)
        if directory:
            dirs.add(directory)
        rel = path.relative_to(src)
        if rel.parts[:2] in (("third_party", "wayland"), ("third_party", "wayland-protocols")):
            if path.suffix == ".xml" and ET.parse(path).findtext("copyright"):
                protocols.add(rel)
    return dirs, protocols


def component_metadata(licenses, src, directory):
    # Use Chromium's metadata parser, including multi-component READMEs and
    # SPECIAL_CASES. Check every explicitly declared file: Chromium's credits
    # generator normally accepts a partial list if at least one file exists.
    key = str(directory)
    if key in licenses.SPECIAL_CASES:
        records = [(key, dict(licenses.SPECIAL_CASES[key]))]
    else:
        records = [(str(p), m) for name in sorted(licenses.METADATA_FILE_NAMES)
                   for p in (src / directory).glob(name)
                   for m in licenses.ParseMetadataFile(str(p), getattr(licenses, "OPTIONAL_FIELDS", []))]
    if not records:
        raise ValueError(f"Missing license metadata for {directory}")
    for origin, record in records:
        declared = record.get("License File", [])
        errors = licenses.ProcessMetadata(record, origin, key, str(src))
        if errors:
            raise ValueError(f"{directory}: {'; '.join(errors)}")
        if record["Shipped"] == licenses.NO:
            continue
        for name in declared:
            resolve = getattr(licenses, "_ResolvePath", None) or licenses.AbsolutePath
            if not resolve(key, name, str(src)):
                raise ValueError(f"{directory}: missing declared license {name}")
        record["License File"] = [str(Path(p).relative_to(src)) if Path(p).is_absolute() else p
                                  for p in record["License File"]]
        yield record


def write_notices(src, build, dest, gn, ninja, roles):
    tools_dir = str(src / "tools/licenses")
    sys.path.insert(0, tools_dir)
    try:
        import licenses  # Chromium's license tooling for this checkout.
    finally:
        sys.path.remove(tools_dir)
    pending = dependency_dirs(licenses, gn, src, build, roles)
    sections = {"Chromium": {Path("LICENSE")}}
    embedded, protocols = source_notices(ninja, src, build, roles)
    pending.update(embedded)
    if protocols:
        sections["Wayland protocol attributions"] = protocols
    seen = set()
    while pending:
        directory = pending.pop()
        if directory in seen:
            continue
        seen.add(directory)
        key = directory.as_posix()
        if key in FORWARDED:
            pending.add(Path(FORWARDED[key]))
            continue
        extra = src / directory / licenses.ADDITIONAL_PATHS_FILENAME
        if extra.exists():
            for path in json.loads(extra.read_text(encoding="utf-8")):
                pending.add((extra.parent / path).resolve().relative_to(src))
        if key in NESTED:
            name, path = NESTED[key]
            sections.setdefault(name, set()).add(Path(path))
            continue
        for record in component_metadata(licenses, src, directory):
            paths = set(map(Path, record["License File"]))
            if key in EXTRA_TEXTS:
                paths.add(directory / EXTRA_TEXTS[key])
            for parent in {directory, *(p.parent for p in paths)}:
                for filename in ("NOTICE", "NOTICE.txt", "NOTICE.md"):
                    if (src / parent / filename).is_file():
                        paths.add(parent / filename)
            sections.setdefault(record["Name"], set()).update(paths)

    version = dict(line.split("=") for line in
                   (src / "chrome/VERSION").read_text().splitlines())
    tag = ".".join(version[k] for k in ("MAJOR", "MINOR", "BUILD", "PATCH"))
    with (dest / NOTICE_FILES[1]).open("w", encoding="utf-8", newline="\n") as out:
        out.write(f"wRD Host and Viewer | Chromium {tag}\n"
                  "wRD source: https://github.com/wingerZYM/wRemoteDesktop\n"
                  f"Chromium source: https://chromium.googlesource.com/chromium/src/+/refs/tags/{tag}\n"
                  "The DEPS file at that tag pins external component sources.\n"
                  "See RUST_LIBRARY_NOTICES.html for Rust standard library attributions.\n")
        for name in sorted(sections, key=str.casefold):
            for path in sorted(sections[name]):
                raw = (src / path).read_bytes()
                if not raw.strip():
                    raise ValueError(f"Empty license file: {path}")
                try:
                    body = raw.decode("utf-8-sig")
                except UnicodeDecodeError:
                    body = raw.decode("latin-1")  # Some upstream notices predate UTF-8.
                if path in protocols:
                    body = ET.fromstring(raw).findtext("copyright").strip()
                out.write(f"\n{'=' * 64}\n{name}\n{path.as_posix()}\n\n")
                out.write(body.replace("\r\n", "\n") + "\n")
    for source, name in (
        ("remote_desktop/LICENSE", NOTICE_FILES[0]),
        ("third_party/rust-toolchain/share/doc/rustc/COPYRIGHT-library.html", NOTICE_FILES[2]),
    ):
        if not (src / source).stat().st_size:
            raise ValueError(f"Empty license file: {source}")
        shutil.copyfile(src / source, dest / name)
    return ({src / p for paths in sections.values() for p in paths} |
            {p for d in seen for name in licenses.METADATA_FILE_NAMES
             for p in (src / d).glob(name)} |
            {src / "remote_desktop/LICENSE", src / "chrome/VERSION",
             src / "third_party/rust-toolchain/share/doc/rustc/COPYRIGHT-library.html"})
