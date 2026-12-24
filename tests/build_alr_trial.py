"""Build a private 159 mac-x64 probe trial from the test cache, never a package.

Run from Chromium src after building the unmodified test client. Only the
private copies emit P1 records. The native arm removes the ALR interval
override, while both arms retain every other field trial and rate policy.
"""
import argparse
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys


def replace(text, source, target):
    if text.count(source) != 1:
        raise ValueError("Review WebRTC 159 hook: " + source)
    return text.replace(source, target)


# Match the card's clock. No RTP identifiers, payload or peer details.
HEADER = r"""
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <time.h>
namespace {
template <typename... Args>
void P1Record(const char* event, Args... values) {
  const auto us = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000;
  flockfile(stderr);
  std::fprintf(stderr, "P1 %llu %s", static_cast<unsigned long long>(us), event);
  (std::fprintf(stderr, " %lld", static_cast<long long>(values)), ...);
  std::fputc('\n', stderr);
  funlockfile(stderr);
}
}  // namespace
"""


def trials(text):
    return replace(text, '    return "alr_interval:30s";', """
    const char* arm = std::getenv("WRD_TEST_ALR");
    const bool native = arm && std::string_view(arm) == "native";
    P1Record("arm", native);
    if (native)
      return environment_.field_trials().Lookup(trial);
    return "alr_interval:30s";""")


def probe(text):
    text = replace(text, "  Reset(Timestamp::Zero());", """
  P1Record("period", config_.alr_probing_interval.Get().ms());
  Reset(Timestamp::Zero());""")
    text = replace(text, "  MaybeLogProbeClusterCreated(event_log_, config);", """
  P1Record("cluster", config.id, bitrate.bps(), config.target_duration.ms(),
           config.target_probe_count, alr_start_time_.has_value(),
           bandwidth_limited_cause_);
  MaybeLogProbeClusterCreated(event_log_, config);""")
    return replace(text, """  if (TimeForAlrProbe(at_time) || TimeForNetworkStateProbe(at_time)) {
    return InitiateProbing(
        at_time, std::array{estimated_bitrate_ * config_.alr_probe_scale},
        true);""", """  const bool p1_alr = TimeForAlrProbe(at_time);
  if (p1_alr || TimeForNetworkStateProbe(at_time)) {
    auto probes = InitiateProbing(
        at_time, std::array{estimated_bitrate_ * config_.alr_probe_scale},
        true);
    P1Record("periodic", p1_alr, bandwidth_limited_cause_,
             estimated_bitrate_.bps(), probes.empty() ? -1 : probes.front().id);
    return probes;""")


def alr(text):
    return replace(text, "  if (state_changed) {", """
  if (state_changed) {
    P1Record("alr", alr_started_time_.has_value());""")


def network(text):
    text = replace(text, "      probe_bitrate_estimator_->HandleProbeAndEstimateBitrate(feedback);",
                   """      const auto p1 = probe_bitrate_estimator_->HandleProbeAndEstimateBitrate(feedback);
      P1Record("feedback", feedback.sent_packet.pacing_info.probe_cluster_id,
               p1 ? p1->bps() : -1);""")
    return replace(text, "      alr_start_time.has_value());\n\n  if (result.updated) {", """
      alr_start_time.has_value());
  P1Record("bwe", alr_start_time.has_value(),
           acknowledged_bitrate ? acknowledged_bitrate->bps() : -1,
           probe_bitrate ? probe_bitrate->bps() : -1,
           result.updated && result.probe,
           result.updated ? result.target_bitrate.bps() : -1,
           GetBandwidthLimitedCause(bandwidth_estimation_.loss_based_state(),
                                    bandwidth_estimation_.IsRttAboveLimit(),
                                    delay_based_bwe_->last_state()),
           last_loss_based_target_rate_.bps());

  if (result.updated) {""")


def egress(text):
    call = "  const bool send_success = SendPacketToNetwork(*packet, options, pacing_info);"
    return replace(text, call, call + """
  if (send_success && (packet->packet_type() == RtpPacketMediaType::kPadding ||
                       pacing_info.probe_cluster_id != PacedPacketInfo::kNotAProbe)) {
    P1Record("sent", pacing_info.probe_cluster_id, packet->size(),
             packet->packet_type() == RtpPacketMediaType::kPadding);
  }""")


def sender_viewport(text):
    # A VM with only a small software display cannot provide a 4K viewport.
    # Pin the *request* in both arms. Real capture, scaling and both bitrate
    # limits remain under test. Never use this build to judge screen timing.
    return replace(text, "void MacViewportConnection::SetViewport(remote_desktop::VideoViewport size) {",
                   """void MacViewportConnection::SetViewport(remote_desktop::VideoViewport size) {
  if (size.valid()) {
    P1Record("viewport", size.width, size.height, 3840, 2160);
    size = {3840, 2160};
  }""")


GCC = "obj/third_party/webrtc/modules/congestion_controller/goog_cc/"
WRD = "obj/remote_desktop/shared/"
EXE = "obj/remote_desktop/wRemoteDesktop_executable/wRemoteDesktop"
COPIES = [
    (WRD + "desktop_field_trials/desktop_field_trials.o", trials, None),
    (WRD + "session_egress/session_egress.o", egress, None),
    (GCC + "probe_controller/probe_controller.o", probe, GCC + "libprobe_controller.a"),
    (GCC + "alr_detector/alr_detector.o", alr, GCC + "libalr_detector.a"),
    (GCC + "goog_cc/goog_cc_network_control.o", network, GCC + "libgoog_cc.a"),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--compile-only", action="store_true")
    parser.add_argument("--sender-4k", action="store_true",
                        help="test both senders with a synthetic 3840x2160 viewport request")
    args = parser.parse_args()
    src = Path.cwd()
    build = src / "out/wrd-test/mac-x64"
    out = args.output.resolve()
    if (not (src / "chrome/VERSION").read_text().startswith("MAJOR=159\n") or
            not (src / "remote_desktop/tests" / Path(__file__).name).samefile(__file__) or
            out.is_relative_to(build) or any(ch.isspace() for ch in str(out))):
        parser.error("Run from matching 159 src and use a separate empty trial directory")
    settings = (build / "args.gn").read_text().splitlines()
    if not all(v in settings for v in ('target_os = "mac"', 'target_cpu = "x64"',
                'is_debug = false', 'is_component_build = false', 'is_official_build = true')):
        parser.error("Use the mac-x64 Release test configuration")
    out.mkdir(parents=True, exist_ok=False)

    def command(target):
        return shlex.split(subprocess.check_output([
            src / "third_party/ninja/ninja", "-C", build, "-t", "commands", "-s", target
        ], cwd=src, text=True))

    rules = (build / "obj/remote_desktop/wRemoteDesktop_executable.ninja").read_text().splitlines()
    rule, = [r for r in rules if r.startswith("build " + EXE + " ") and ": link " in r]
    objects = rule.split(": link ", 1)[1].split(" |", 1)[0].split()
    copies = list(COPIES)
    if args.sender_4k:
        copies.append(("obj/remote_desktop/host/mac/host_core/viewport_budget.o",
                       sender_viewport, None))
    for obj, transform, archive in copies:
        cmd = command(obj)
        if (not cmd[0].endswith("clang++") or cmd[-4] != "-c" or
                cmd[-2:] != ["-o", obj] or cmd.count("-MF") != 1):
            raise ValueError("Unexpected compile command for " + obj)
        source = build / cmd[-3]
        if transform is egress and not source.exists() and args.compile_only:
            source = out / "prepared_egress.cc"
            subprocess.run([sys.executable, src / "remote_desktop/shared/prepare_egress.py",
                            src / "third_party/webrtc/modules/rtp_rtcp/source/rtp_sender_egress.cc",
                            source], check=True)
        copy = out / source.name
        copy.write_text(HEADER + transform(source.read_text()))
        compiled = str(out / Path(obj).name)
        cmd[-3], cmd[-1] = str(copy), compiled
        cmd[cmd.index("-MF") + 1] = compiled + ".d"
        subprocess.run(cmd, cwd=build, check=True)
        original = archive or obj
        if objects.count(original) != 1:
            raise ValueError("Unexpected link inputs for " + original)
        if archive:
            # Only substitute an archive if it has exactly the one member.
            ninja = build / GCC / (Path(archive).stem[3:] + ".ninja")
            line, = [s for s in ninja.read_text().splitlines() if s.startswith("build " + archive + ": alink ")]
            if line.split(" |")[0].split()[3:] != [obj]:
                raise ValueError("Review archive members for " + archive)
        objects[objects.index(original)] = compiled

    cmd = command(EXE)
    old = "-Wcrl,unstripped," + str(build)
    if (not cmd[0].startswith("TOOL_VERSION=") or cmd[cmd.index("-o")+1] != EXE or
            cmd.count("@" + EXE + ".rsp") != 1 or cmd.count(old) != 1 or
            "  rspfile_content = ${in} ${frameworks} ${swiftmodules} ${solibs} ${libs}"
            not in (build / "toolchain.ninja").read_text().splitlines()):
        raise ValueError("Review the macOS link rule")
    for group in ("frameworks", "swiftmodules", "solibs", "libs"):
        for line in rules:
            if line.startswith("  " + group + " ="):
                objects.extend(shlex.split(line.split("=", 1)[1]))
    if args.compile_only:
        return
    app = out / "wRemoteDesktop.app"
    shutil.copytree(build / app.name, app, symlinks=True)
    rsp = out / "trial.rsp"
    rsp.write_text(shlex.join(objects) + "\n")
    cmd[cmd.index("@" + EXE + ".rsp")] = "@" + str(rsp)
    cmd[cmd.index(old)] = "-Wcrl,unstripped," + str(out)
    cmd[cmd.index("-o")+1] = str(app / "Contents/MacOS/wRemoteDesktop")
    env = dict(os.environ, TOOL_VERSION=cmd.pop(0).split("=", 1)[1])
    subprocess.run(cmd, cwd=build, env=env, check=True)
    sys.path.insert(0, str(src / "remote_desktop/tools"))
    from build import sign_bundle
    version = ".".join(line.split("=")[1] for line in
                       (src / "remote_desktop/VERSION").read_text().splitlines() if line)
    sign_bundle(app, "x64", version)


if __name__ == "__main__":
    main()
