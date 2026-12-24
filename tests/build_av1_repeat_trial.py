"""Build an isolated A/B client from completed Linux 159 Release outputs."""
import argparse
from pathlib import Path
import shlex
import subprocess


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Review the Chromium 159 test hook at {old!r}")
    return text.replace(old, new)


INCLUDE = '#include "remote_desktop/tests/av1_repeat_trial.h"\n'
REPORT = """
  const bool allow_trial =
      base::CommandLine::ForCurrentProcess()->HasSwitch("wrd-test-av1-repeat") &&
      !base::CommandLine::ForCurrentProcess()->HasSwitch("wrd-adaptive-video") &&
      interval && interval->duration_ms >= 500 && interval->duration_ms <= 1500;
  const bool active = av1_trial::trial.Sample(allow_trial, fields,
      base::TimeTicks::Now().since_origin().InMilliseconds());
  sample.Set("trial_active", int(active));
  sample.Set("trial_extensions", av1_trial::trial.extensions());
"""
TIMER = """
    if (codec_type_ == webrtc::kVideoCodecAV1 &&
        top_off_interval < base::Milliseconds(250) &&
        remote_desktop::av1_trial::trial.Extend(
            base::TimeTicks::Now().since_origin().InMilliseconds())) {
      top_off_interval = base::Milliseconds(250);
    }
"""


def diagnostics(text):
    for needle in ("void ClearInterval(Store& s) {", "void Begin(bool host) {",
                   "void End(bool success) {"):
        text = replace_once(text, needle, needle + "\n  av1_trial::trial.Reset();")
    needle = '  if (name == "VIDEO_LIMIT" || name == "VIDEO_SENDER_LIMIT") {'
    text = replace_once(text, needle, """  if (name == "VIDEO_LIMIT" || name == "VIDEO_SENDER_LIMIT" ||
      name == "VIDEO_ENCODER" || name == "VIDEO_ENCODER_PATH" ||
      name == "ICE_SELECTED") {
    av1_trial::trial.Reset();
  }
""" + needle)
    needle = '  return "VIDEO_SAMPLE " + Json(sample);'
    return INCLUDE + '#include "base/command_line.h"\n' + replace_once(
        text, needle, REPORT + needle)


def wrapper(text):
    needle = "    top_off_timer_.Start(FROM_HERE, top_off_interval, this,"
    return INCLUDE + replace_once(text, needle, TIMER + needle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    src = Path.cwd()
    build = args.build_dir.resolve()
    out = args.output.resolve()
    if (not (src / "chrome/VERSION").read_text().startswith("MAJOR=159\n") or
            not build.is_relative_to(src / "out") or
            not (src / "remote_desktop/tests" / Path(__file__).name).samefile(__file__)):
        parser.error("Run from the matching Chromium 159 src with its own build outputs")
    settings = (build / "args.gn").read_text().splitlines()
    if not all(s in settings for s in ('target_os = "linux"', 'target_cpu = "x64"',
                                       "is_debug = false", "is_component_build = false")):
        parser.error("Use the Linux x64 Release client output")
    out.mkdir(parents=True, exist_ok=False)

    def command(target):
        lines = subprocess.check_output(
            [src / "third_party/ninja/ninja", "-C", build, "-t", "commands", target],
            text=True).splitlines()
        return shlex.split(lines[-1])

    # Recompile only the two instrumented copies. Keep the generated tree,
    # original object files, depfiles and the packaged client untouched.
    inputs = (build / "obj/remote_desktop/wRemoteDesktop.ninja").read_text()
    rule, = [s for s in inputs.splitlines() if s.startswith("build ./wRemoteDesktop: link ")]
    objects = rule.split(" link ", 1)[1].split(" |", 1)[0].split()
    for path, transform in (("shared/diagnostics/diagnostics", diagnostics),
                            ("host/codec/encoders/wrapper", wrapper)):
        obj = f"obj/remote_desktop/{path}.o"
        cmd = command(obj)
        if (not cmd[0].endswith("clang++") or cmd[-4] != "-c" or cmd[-2:] != ["-o", obj]
                or objects.count(obj) != 1 or cmd.count("-MF") != 1):
            raise ValueError(f"Review compile command for {obj}")
        source = build / cmd[-3]
        copy = out / source.name
        copy.write_text(transform(source.read_text()))
        replacement = str(out / Path(obj).name)
        cmd[-3] = str(copy)
        cmd[-1] = replacement
        cmd[cmd.index("-MF") + 1] = replacement + ".d"
        subprocess.run(cmd, cwd=build, check=True)
        objects[objects.index(obj)] = replacement

    cmd = command("wRemoteDesktop")
    if (cmd[2] != "--output=./wRemoteDesktop" or cmd[cmd.index("-o") + 1] != "./wRemoteDesktop"
            or cmd.count("@./wRemoteDesktop.rsp") != 1 or
            "  rspfile_content = ${in}" not in (build / "toolchain.ninja").read_text().splitlines()):
        raise ValueError("Review the Linux client link rule")
    target = str(out / "wRemoteDesktop")
    rsp = out / "trial.rsp"
    rsp.write_text(shlex.join(objects) + "\n")
    cmd[2] = "--output=" + target
    cmd[cmd.index("-o") + 1] = target
    cmd[cmd.index("@./wRemoteDesktop.rsp")] = "@" + str(rsp)
    subprocess.run(cmd, cwd=build, check=True)


if __name__ == "__main__":
    main()
