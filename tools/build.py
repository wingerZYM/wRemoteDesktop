#!/usr/bin/env python3
"""Build and package the desktop clients from their matching Chromium checkout."""

import argparse
from contextlib import nullcontext
import json
import os
from pathlib import Path
import platform
import plistlib
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import zipfile

import build_cache


PLATFORMS = ("win-x64", "linux-x64", "mac-arm64", "mac-x64")
HOST_TOOLS = {"Windows": "win", "Linux": "linux64", "Darwin": "mac"}
CLIENT = "wRemoteDesktop"


def tool(path):
    if path.is_file():
        return str(path)
    found = shutil.which(path.name)
    if not found:
        raise FileNotFoundError(f"Missing {path.name} (looked in {path} and PATH)")
    return found


def read_version(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines() if "=" in line)


def compile_clients(src, output, target, options):
    system = platform.system()
    target_os, arch = target.split("-")
    args = [f'target_os="{target_os}"', f'target_cpu="{arch}"',
            "is_debug=false", "is_component_build=false", "is_official_build=true",
            "symbol_level=0", "chrome_pgo_phase=0", "use_remoteexec=false"]
    env = os.environ.copy()
    if target_os == "win" and options.windows_hardware_encoding:
        args.append("wrd_windows_h264=true")
    if target_os == "linux" and options.linux_hardware_encoding:
        args.append("wrd_linux_hardware_encoding=true")
    if target_os == "linux" and options.gstreamer_include_dir:
        args.append("wrd_gstreamer_include_dir=" + json.dumps(str(options.gstreamer_include_dir.resolve())))
    if target_os == "mac":
        if options.mac_hardware_encoding:
            args.append("wrd_mac_hardware_encoding=true")
        if options.mac_toolchain_args:
            args.insert(0, options.mac_toolchain_args.read_text(encoding="utf-8") + "\n")
        args.extend(["enable_stripping=true", "strip_debug_info=true", "enable_dsyms=false"])
        if system == "Linux":
            args.extend(["use_system_xcode=false", "wrd_mac_sign_after_link=true"])
        else:
            args.append("use_system_xcode=true")
    else:
        args.append("icu_use_data_file=true")
        if target_os == "linux":
            args.append("optimize_for_size=true")
        elif system == "Linux":
            args.append('cc_wrapper="env _CL_=/clang:-Oz"')
        else:
            env["_CL_"] = (env.get("_CL_", "") + " /clang:-Oz").strip()

    suffix = ".exe" if system == "Windows" else ""
    gn = tool(src / "buildtools" / HOST_TOOLS[system] / ("gn" + suffix))
    ninja = options.ninja or tool(src / "third_party/ninja" / ("ninja" + suffix))
    pattern = "/*" if options.profile == "test" else ":clients"
    filters = ["--root-pattern=//remote_desktop" + pattern]
    subprocess.run([gn, "gen", output, "--fail-on-unused-args", "--root-target=//remote_desktop",
                    *filters, "--args=" + " ".join(args)], cwd=src, env=env, check=True)
    limit = ["-j", str(options.jobs)] if options.jobs else []
    targets = (options.test_target or ["wrd_unittests"]) if options.profile == "test" else [CLIENT]
    subprocess.run([ninja, "-C", output, *limit, *targets], cwd=src, env=env, check=True)


def sign_bundle(app, arch, version):
    contents = app / "Contents"
    with (contents / "Info.plist").open("rb") as stream:
        info = plistlib.load(stream)
    if (info.get("CFBundleIdentifier") != "local.remote-desktop." + CLIENT or
            info.get("CFBundleExecutable") != app.stem or
            info.get("CFBundleVersion") != version or
            info.get("CFBundleShortVersionString") != version):
        raise ValueError(f"Unexpected executable or version in {app}/Contents/Info.plist")
    binary = contents / "MacOS" / app.stem
    with binary.open("rb") as stream:
        header = stream.read(16)
    # Our packages contain a single 64-bit little-endian Mach-O executable.
    if len(header) != 16:
        raise ValueError(f"Incomplete Mach-O header at {binary}")
    magic, cpu, _, filetype = struct.unpack("<4I", header)
    expected_cpu = {"arm64": 0x0100000c, "x64": 0x01000007}[arch]
    if (magic, cpu, filetype) != (0xfeedfacf, expected_cpu, 2):
        raise ValueError(f"Expected a thin {arch} Mach-O executable at {binary}")

    if sys.platform == "darwin":
        subprocess.run(["codesign", "--force", "--sign", "-", app], check=True)
        subprocess.run(["codesign", "--verify", "--deep", "--strict", app], check=True)
    else:
        # Ignore any user signing identity/configuration for this ad-hoc package.
        subprocess.run(["rcodesign", "sign", "-C", os.devnull, app], check=True)
        directory = subprocess.check_output(["rcodesign", "extract", "-C", os.devnull,
                                             "code-directory-raw", binary])
        if not directory.startswith(bytes.fromhex("fa de 0c 02")):
            raise ValueError(f"Missing CodeDirectory in {binary}")
    with (contents / "_CodeSignature/CodeResources").open("rb") as stream:
        seal = plistlib.load(stream)
    if "files2" not in seal:
        raise ValueError(f"Missing resource seal in {app}")


def stage(src, build, dest, target, version):
    dest.mkdir()
    # Full dependency notices are embedded in each client executable.
    shutil.copyfile(src / "remote_desktop/LICENSE", dest / "LICENSE")
    if target.startswith("mac-"):
        app = dest / (CLIENT + ".app")
        shutil.copytree(build / app.name, app, symlinks=True)
        sign_bundle(app, target.split("-")[1], version)
    elif target == "win-x64":
        shutil.copy2(build / (CLIENT + ".exe"), dest)
    else:
        strip = tool(src / "third_party/llvm-build/Release+Asserts/bin/llvm-strip")
        client = build / CLIENT
        subprocess.run([strip, "--strip-unneeded", "-o", dest / client.name,
                        client], check=True)
        shutil.copymode(client, dest / client.name)


def archive(directory, path):
    if path.suffix == ".zip":
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as package:
            for entry in sorted(directory.iterdir()):
                package.write(entry, entry.name)
    else:
        # tar preserves executable modes and symlinks inside .app bundles.
        with tarfile.open(path, "w:gz") as package:
            for entry in sorted(directory.iterdir()):
                package.add(entry, arcname=entry.name)


def main():
    repo = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--linux-hardware-encoding", action="store_true",
                        help="enable VA-API (default)")
    parser.add_argument("--gstreamer-include-dir", type=Path, help="GStreamer 1.0 SDK headers")
    parser.add_argument("--mac-hardware-encoding", action="store_true",
                        help="enable VideoToolbox (default)")
    parser.add_argument("--windows-hardware-encoding", "--windows-h264", action="store_true",
                        help="enable Windows hardware encoding and H.264 decoding (default)")
    parser.add_argument("--profile", choices=build_cache.PROFILES, default="dev",
                        help="reuse src/out/wrd-{dev,test,release} per checkout")
    parser.add_argument("--test-target", action="append", help="Ninja test target (repeatable)")
    parser.add_argument("--clean", action="store_true", help="preview managed cache removal")
    parser.add_argument("--apply", action="store_true", help="execute --clean")
    parser.add_argument("--platform", nargs="+", choices=PLATFORMS,
                        help="one or more targets, built in the supplied order")
    parser.add_argument("--src-root", type=Path, default=Path(__file__).absolute().parents[2],
                        help="Chromium src containing this checkout at remote_desktop")
    parser.add_argument("--build-root", type=Path, help="custom GN outputs, excluded from managed cleanup")
    parser.add_argument("--dist-dir", type=Path, help="packages (default: remote_desktop/out/dist)")
    parser.add_argument("--mac-toolchain-args", type=Path, metavar="FILE",
                        help="optional GN settings for a locally provisioned Apple SDK/toolchain")
    parser.add_argument("--ninja", help="Ninja executable (default: checkout, then PATH)")
    parser.add_argument("-j", "--jobs", type=int, help="maximum parallel Ninja jobs per target")
    options = parser.parse_args()
    system = platform.system()
    if options.jobs is not None and options.jobs < 1:
        parser.error("--jobs must be positive")
    src = options.src_root.resolve()
    if (src / "remote_desktop").resolve() != repo or not (src / ".gn").is_file():
        parser.error("--src-root must be a Chromium src with this exact remote_desktop checkout")
    major = read_version(src / "chrome/VERSION")["MAJOR"]
    targets = list(dict.fromkeys(options.platform or []))
    if options.clean:
        if options.build_root or options.dist_dir or options.test_target:
            parser.error("--clean only accepts managed caches selected by profile and platform")
        build_cache.clean(src, options.profile, targets or PLATFORMS, major, options.apply)
        return
    if options.apply or not targets:
        parser.error("specify --platform for a build, or use --clean with --apply")
    if options.test_target and (options.profile != "test" or
                                any(not t or t.startswith("-") for t in options.test_target)):
        parser.error("--test-target requires --profile test and a Ninja target")
    if options.profile == "test" and options.dist_dir:
        parser.error("test builds do not create packages")
    if options.profile == "release" and not options.dist_dir:
        parser.error("set --dist-dir to a separate release or candidate archive directory")
    if options.linux_hardware_encoding and "linux-x64" not in targets:
        parser.error("--linux-hardware-encoding requires --platform linux-x64")
    if options.gstreamer_include_dir and "linux-x64" not in targets:
        parser.error("--gstreamer-include-dir requires --platform linux-x64")
    if options.mac_hardware_encoding and not any(target.startswith("mac-") for target in targets):
        parser.error("--mac-hardware-encoding requires a macOS target")
    if options.windows_hardware_encoding and "win-x64" not in targets:
        parser.error("--windows-hardware-encoding requires --platform win-x64")
    allowed = {"Linux": PLATFORMS, "Windows": ("win-x64",), "Darwin": ("mac-arm64", "mac-x64")}
    for target in targets:
        if target not in allowed.get(system, ()):
            parser.error(f"{system} cannot build {target} with this toolchain")
    dist = None if options.profile == "test" else (options.dist_dir or repo / "out/dist").resolve()
    build_root = build_cache.layout(src, options.profile, options.build_root, dist)
    managed = build_root == build_cache.root(src, options.profile)
    with build_cache.lock(build_root) if managed else nullcontext():
        outputs = {}
        for target in targets:
            if managed:
                outputs[target] = build_cache.check(src, options.profile, target, major, create=True)
            else:
                output = (build_root / target).resolve()
                build_cache.layout(src, options.profile, output, dist)
                outputs[target] = output
        if options.profile == "test":
            for target, output in outputs.items():
                compile_clients(src, output, target, options)
            return
        package(src, repo, outputs, major, dist, options)


def package(src, repo, outputs, major, dist, options):
    targets = list(outputs)
    if platform.system() == "Linux" and any(t.startswith("mac-") for t in targets):
        if not shutil.which("rcodesign"):
            parser.error("rcodesign is required for macOS cross-builds")
    version_fields = read_version(repo / "VERSION")
    version = ".".join(version_fields[k] for k in ("MAJOR", "MINOR", "PATCH"))
    if any((dist / name).exists() for name in ("SHA256SUMS", "SHA256SUMS.txt", "BUILD_INFO.json")):
        raise ValueError(f"Refusing to modify a finalized archive in {dist}")
    if options.profile == "release":
        for target in targets:
            if any(dist.glob(f"wRD-{version}-{major}-{target}.*")):
                raise ValueError(f"Refusing to replace an existing release package in {dist}")
    dist.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".wrd-", dir=dist) as tmp:
        workspace = Path(tmp)
        for target in targets:
            output = outputs[target]
            print(f"Building {target} in {output}", flush=True)
            compile_clients(src, output, target, options)
            stage(src, output, workspace / target, target, version)

        # Every requested bundle must sign successfully before creating any archive.
        packages = []
        for target in targets:
            extension = ".zip" if target == "win-x64" else ".tar.gz"
            path = workspace / f"wRD-{version}-{major}-{target}{extension}"
            archive(workspace / target, path)
            packages.append(path)
        for path in packages:
            final = dist / path.name
            if options.profile == "release":
                # Publish a completed file without overwriting concurrent output.
                try:
                    os.link(path, final)
                except FileExistsError:
                    raise
                except OSError:
                    # Some removable and network filesystems lack hard links.
                    with final.open("xb") as output:
                        try:
                            with path.open("rb") as source:
                                shutil.copyfileobj(source, output)
                            output.flush()
                        except BaseException:
                            output.close()
                            final.unlink()
                            raise
            else:
                os.replace(path, final)
            print(final, flush=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Build failed: {error}")
