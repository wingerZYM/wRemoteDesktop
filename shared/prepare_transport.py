"""Adapt the Chromium ICE policy and selected-pair callback in our own target."""
from pathlib import Path
import sys

source, context, stream, output, context_output, stream_output = map(Path, sys.argv[1:7])
text = source.read_text(encoding="utf-8")


def insert_after(anchor, addition):
    global text
    if text.count(anchor) != 1:
        raise ValueError("Review upstream WebrtcTransport: " + anchor)
    text = text.replace(anchor, anchor + addition)


insert_after('#include "remoting/protocol/webrtc_transport.h"',
             '\n#include "remote_desktop/shared/runtime.h"')
insert_after('#include "remote_desktop/shared/runtime.h"',
             '\n#include "remote_desktop/shared/desktop_field_trials.h"'
             '\n#include "third_party/webrtc/api/environment/environment_factory.h"')
insert_after("    pcf_deps.env = WebRtcEnvironment();", """
    if (encoder_factory) {
      webrtc::EnvironmentFactory environment(*pcf_deps.env);
      environment.Set(std::make_unique<remote_desktop::DesktopFieldTrials>(*pcf_deps.env));
      pcf_deps.env = environment.Create();
    }
""")
insert_after("    webrtc::PeerConnectionInterface::RTCConfiguration rtc_config;", """
    if (remote_desktop::UseRelayOnly())
      rtc_config.type = webrtc::PeerConnectionInterface::kRelay;
""")
insert_after("      event.selected_candidate_pair.remote_candidate();", """
  remote_desktop::Status(base::StringPrintf(
      "ICE_SELECTED policy=%s local=%s remote=%s transport=%s candidate_protocol=%s",
      remote_desktop::UseRelayOnly() ? "relay" : "all",
      std::string(local_candidate.type_name()).c_str(),
      std::string(remote_candidate.type_name()).c_str(), transport_protocol.c_str(),
      std::string(local_candidate.protocol()).c_str()));
""")
options = sys.argv[7:]
decoders = {
    "--windows-h264": ("win/h264", "WithWindowsVideoDecoders"),
    "--mac-decoder": ("mac/codec", "WithMacVideoDecoders"),
    "--linux-decoder": ("linux/codec", "WithLinuxVideoDecoders"),
}
if options and options[0] in decoders:
    header, factory = decoders[options[0]]
    insert_after('#include "remote_desktop/shared/runtime.h"',
                 f'\n#include "remote_desktop/viewer/{header}/decoder.h"')
    insert_after('pcf_deps.video_decoder_factory = webrtc::CreateBuiltinVideoDecoderFactory();', f"""
    if (!pcf_deps.video_encoder_factory)
      pcf_deps.video_decoder_factory = remote_desktop::{factory}(
          std::move(pcf_deps.video_decoder_factory));
""")
if options:
    # Each call moves one common payload to the front. Missing formats are ignored.
    preference = """
  sdp_message.SetPreferredVideoFormat(webrtc::SdpVideoFormat::H264());
  sdp_message.SetPreferredVideoFormat(webrtc::SdpVideoFormat::AV1Profile0());
"""
    if options in (["--host-codecs"], ["--mac-decoder"], ["--linux-decoder"]):
        role = "SERVER" if options == ["--host-codecs"] else "CLIENT"
        lines = ["  " + line for line in preference.strip("\n").splitlines()]
        preference = f"\n  if (transport_context_->role() == TransportRole::{role}) {{\n" + "\n".join(lines) + "\n  }\n"
    insert_after("  UpdateCodecParameters(sdp_message, /*incoming=*/false);", preference)
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(text, encoding="utf-8")

# The upstream debug dump includes the TURN password in clear text.
text = context.read_text(encoding="utf-8")
for field in ("username", "password"):
    line = f'    ss << "      {field}: " << turn_server.credentials.{field} << "\\n";\n'
    if text.count(line) != 1:
        raise ValueError("Review upstream TURN credential logging")
    text = text.replace(line, "")
context_output.write_text(text, encoding="utf-8")

# Keep Chromium's interface binding, TURN framing, read/write loop and UDP
# path. Only the verified TLS client option gets a TLS handshake over TCP.
text = stream.read_text(encoding="utf-8")
insert_after('#include "remoting/protocol/stream_packet_socket.h"',
             '\n#include "remote_desktop/shared/turn_tls_stream.h"')
old = "  if (tls_opts) {"
if text.count(old) != 1:
    raise ValueError("Review upstream TURN TLS options")
text = text.replace(old, "  if (tls_opts && tls_opts != webrtc::PacketSocketFactory::OPT_TLS) {")
insert_after("  socket->SetNoDelay(true);", """
  if (tls_opts) {
    const auto name = remote_address.hostname().empty()
                          ? remote_address.ipaddr().ToString()
                          : remote_address.hostname();
    return Init(remote_desktop::MakeTurnTlsStream(std::move(socket), name,
                                                  remote_address.port()),
                StunTcpPacketProcessor::GetInstance());
  }
""")
stream_output.write_text(text, encoding="utf-8")
