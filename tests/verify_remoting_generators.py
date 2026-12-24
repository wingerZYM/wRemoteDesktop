"""Check the local Host and WebRTC adaptations against a matching Chromium tree."""
import argparse
import ast
from pathlib import Path
import re
import subprocess
import sys
import tempfile


REPO = Path(__file__).resolve().parents[1]


def generate_action(src, out, build, script, flags=()):
    # Read the GN lists because upstream filenames and argument order vary.
    rule = re.search(r'script\s*=\s*"(?:\.\./)?' + re.escape(script.name) + r'"\s*'
                     r'inputs\s*=\s*(\[[^\]]*\])\s*outputs\s*=\s*(\[[^\]]*\])',
                     build.read_text(encoding="utf-8"))
    if not rule:
        raise ValueError(f"Review {script.name} arguments in {build}")
    inputs = [src / path.removeprefix("//") for path in ast.literal_eval(rule[1])]
    outputs = [out / Path(path).name for path in ast.literal_eval(rule[2])]
    subprocess.run([sys.executable, "-B", script, *flags, *inputs, *outputs], check=True)


def generate_host(src, platform, out):
    host = REPO / "host"
    build = (host if platform == "win" else host / platform) / "BUILD.gn"
    flags = [] if platform == "win" else ["--" + platform]
    generate_action(src, out, build, host / "prepare_host.py", flags)
    if platform == "linux":
        generate_action(src, out, build, host / "linux/prepare_x11_input.py")
        strategy = (out / "host_x11_strategy.cc").read_text()
        assert "remote_desktop::CreateX11Input(" in strategy
        injector = (out / "session_input_x11.cc").read_text()
        assert injector.count("Clipboard::Create()") == 1
        assert ("if (remote_desktop::prefs::Session().send_text())\n"
                "    clipboard_ = Clipboard::Create();") in injector
        for call in ("Start", "InjectClipboardEvent"):
            assert f"if (clipboard_)\n    clipboard_->{call}(" in injector
        for call in ("InitMouseButtonMap();", "core_->InjectKeyEvent(", "core_->InjectMouseEvent("):
            assert call in injector
    else:
        injector = (out / "host_input_injector.cc").read_text()
        assert injector.count("remote_desktop::CreateHostTextClipboard()") == 1
        assert "Clipboard::Create()" not in injector
        if platform == "mac":
            assert "has_wheel_delta_" not in injector
            assert injector.count(
                "if (event.wheel_delta_x() != 0 || event.wheel_delta_y() != 0) {") == 1
            assert re.search(r"BindOnce\(CreateAndPostScrollWheelEvent, event\.wheel_delta_x\(\),"
                             r"\s+event\.wheel_delta_y\(\)", injector)
    return (out / "support_peer.cc").read_text(encoding="utf-8")


def check_continue(src, platform, out):
    upstream = src / "remoting/host"
    suffix = "mm" if platform == "mac" else "cc"
    prompt = upstream / f"continue_window_{platform}.{suffix}"
    controller = upstream / "continue_window.cc"
    output = out / f"prompt.{suffix}"
    subprocess.run([sys.executable, "-B", REPO / "host/prepare_continue.py",
                    prompt, upstream / "continue_window.h", controller, output], check=True)
    body = output.read_text()
    assert "class WRDContinueWindow : public HostWindow" in body
    assert "base::Minutes(remote_desktop::prefs::ApprovedMinutes())" in body
    assert body.count("WRDReminderInterval()") == 3
    assert "kSessionExpirationTimeout" not in body
    for key in ("base::Minutes(5)", "SetDisableInputs(true)", "SetDisableInputs(false)",
                "kInitialActivationDelay", "activation_delay_timer_.IsRunning()"):
        assert body.count(key) == controller.read_text().count(key), key


def generate_transport(src, flags, out):
    protocol = src / "remoting/protocol"
    inputs = ["webrtc_transport.cc", "transport_context.cc", "stream_packet_socket.cc"]
    outputs = ["session_transport.cc", "session_transport_context.cc",
               "session_stream_packet_socket.cc"]
    subprocess.run([sys.executable, "-B", REPO / "shared/prepare_transport.py",
                    *(protocol / name for name in inputs), *(out / name for name in outputs),
                    *flags], check=True)
    return (out / outputs[0]).read_text(encoding="utf-8")


def check_host(peer):
    # The upstream handler can still exist. Only advertised capabilities count.
    writes = re.findall(r'\bhost_capabilities_\s*(?:\.|\+?=)[^;]*;', peer)
    advertised = re.sub(r"\s+", "", "".join(writes))
    if "kRtcLogTransferCapability" in advertised or "rtcLogTransfer" in advertised:
        raise AssertionError("Host advertises RTC log transfer")
    for feature in ("SystemAudio", "Route", "Chat", "Upload", "HostSend"):
        if advertised.count(f".append(remote_desktop::k{feature}Capability)") != 1:
            raise AssertionError(f"Expected one Host {feature} capability")
    for marker in ("clipboard.receive_text() ? input_injector_.get() : nullptr",
                   "clipboard.send_text() ? connection_->client_stub() : nullptr",
                   "CreateSwitchableSystemAudio(",
                   "RegisterCreateHandlerCallback(remote_desktop::kChatCapability,",
                   "RegisterCreateHandlerCallback(remote_desktop::kUploadCapability,",
                   "CreateOutgoingChannel(remote_desktop::kHostSendCapability)"):
        if marker not in peer:
            raise AssertionError(f"Missing Host handler: {marker}")


def check_transport(transport):
    # Chromium retains the method definitions. Reject calls, not definitions.
    for pattern in (r"\.event_log_factory\b", r"\bRtcEventLogFactory\b",
                    r"\b(?:Start|Stop)RtcEventLogging\s*\(\s*\)\s*;"):
        match = re.search(pattern, transport)
        if match:
            raise AssertionError(f"RTC recording enabled: {match[0]}")
    for marker in ("CreateModularPeerConnectionFactory(", "transport_->OnIceConnectionChange(",
                   "transport_->OnIceSelectedCandidatePairChanged(", "ICE_SELECTED ",
                   "peer_connection_wrapper_->Selected(local_candidate.type_name(),",
                   "remote_desktop::ConfigureDesktopIce(rtc_config);",
                   "video_stats_.Start(", "video_stats_.Stop("):
        if marker not in transport:
            raise AssertionError(f"Missing transport marker: {marker}")
    # GetTransceivers requires Unified Plan. All three video writers use the
    # same lifetime check, while the idle audio path still uses GetSenders.
    if "rtc_config.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;" not in transport:
        raise AssertionError("Video sender selection requires Unified Plan")
    def method_body(signature):
        start = transport.index(signature)
        indent = transport[transport.rindex("\n", 0, start) + 1:start]
        return transport[start:transport.index("\n" + indent + "}", start)]

    for method in ("bool ApplyAdaptive()", "void WebrtcTransport::UpdateBitrates()",
                   "void WebrtcTransport::OnLocalDescriptionSet("):
        body = method_body(method)
        if body.count("remote_desktop::VideoSendersForUpdate(") != 1 or "GetSenders()" in body:
            raise AssertionError(f"Unchecked video sender lifetime in {method}")
    created = method_body("void WebrtcTransport::OnVideoTransceiverCreated(")
    if "peer_connection_wrapper_->InvalidateRates();" not in created:
        raise AssertionError("A replacement screen may reuse the previous adaptive cap")
    writer = method_body("void WebrtcTransport::SetSenderBitrates(")
    if not re.search(r"if \(parameters\.encodings\.empty\(\)\) \{\s*report_limit\(false\);", writer):
        raise AssertionError("A live sender without encodings must report failure")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--src-root", type=Path, default=Path(__file__).absolute().parents[2])
    src = parser.parse_args().src_root.resolve()
    if (src / "remote_desktop").resolve() != REPO or not (src / "remoting").is_dir():
        parser.error("--src-root must be the Chromium src containing this remote_desktop checkout")
    with tempfile.TemporaryDirectory() as temp:
        out = Path(temp)
        shared = REPO / "shared"
        generate_action(src, out, shared / "BUILD.gn", shared / "prepare_egress.py")
        egress = (out / "session_egress.cc").read_text()
        assert egress.count("H264Observation::Primary(") == 1
        assert "send_success && packet->packet_type() == RtpPacketMediaType::kVideo" in egress
        assert "packet->is_first_packet_of_frame()" in egress
        assert "packet->payload_size()" in egress
        print("PASS primary video egress")
    for platform in ("win", "mac", "linux"):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            check_continue(src, platform, out)
            print("PASS", platform, "continue-sharing controller")
            check_host(generate_host(src, platform, out))
            print("PASS", platform, "Host capabilities and clipboard adapter")
            decoder = [] if platform == "win" else [f"--{platform}-decoder"]
            encoder = "--windows-h264" if platform == "win" else "--host-codecs"
            for name, flags in (("disabled", decoder), ("enabled", [*decoder, encoder])):
                check_transport(generate_transport(src, flags, out / name))
                print("PASS", platform, "transport, hardware codec option", name)


if __name__ == "__main__":
    main()
