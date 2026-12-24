"""Adapt the Chromium ICE policy and selected-pair callback in our own target."""
from pathlib import Path
import sys

source, context, stream, output, context_output, stream_output = map(Path, sys.argv[1:7])
text = source.read_text(encoding="utf-8")


def replace_once(anchor, replacement):
    global text
    if text.count(anchor) != 1:
        raise ValueError("Review upstream WebrtcTransport: " + anchor)
    text = text.replace(anchor, replacement)


def insert_after(anchor, addition):
    replace_once(anchor, anchor + addition)


# Keep WebRTC's default null event log. The Chromium recorder retains up to
# 1,000 packet log sections per peer for rtcLogTransfer, which wRD never uses.
# Our ICE and video diagnostics use independent callbacks and GetStats().
replace_once("    pcf_deps.event_log_factory = std::make_unique<webrtc::RtcEventLogFactory>();\n", "")
replace_once("\n  StartRtcEventLogging();\n", "")
replace_once("""  // Stop recording into the buffer, otherwise WebRTC might try to record
  // events into the buffer while closing the connection, after |this| has been
  // destroyed.
  StopRtcEventLogging();
""", "")

insert_after('#include "remoting/protocol/webrtc_transport.h"',
             '\n#include "remote_desktop/shared/runtime.h"'
             '\n#include "remote_desktop/shared/video_senders.h"')
# M159 flushes stale media and RTX on a new key frame by default. M138
# provides the same pacer behavior as an opt-in on the sending peer.
insert_after('#include "remote_desktop/shared/runtime.h"',
             '\n#include "third_party/webrtc/api/environment/environment_factory.h"'
             '\n#include "third_party/webrtc/api/field_trials_view.h"')
insert_after("    pcf_deps.env = WebRtcEnvironment();", """
    if (encoder_factory && video_.check_relay_config(remote_desktop::UseRelayOnly())) {
      class DesktopFieldTrials final : public webrtc::FieldTrialsView {
       public:
        explicit DesktopFieldTrials(const webrtc::Environment& env) : env_(env) {}
        std::string Lookup(absl::string_view key) const override {
          if (key == "WebRTC-Pacer-KeyframeFlushing")
            return "Enabled";
          return env_.field_trials().Lookup(key);
        }

       private:
        const webrtc::Environment env_;
      };
      webrtc::EnvironmentFactory environment(*pcf_deps.env);
      environment.Set(std::make_unique<DesktopFieldTrials>(*pcf_deps.env));
      pcf_deps.env = environment.Create();
    }
""")
insert_after('#include "remote_desktop/shared/runtime.h"',
             '\n#include "remote_desktop/shared/ice_fallback.h"')
insert_after("    pcf_deps.adm = audio_module_;", """
    const bool relay_only = remote_desktop::UseRelayOnly();
    if (!relay_only)
      pcf_deps.env = remote_desktop::WithStreamRelayGathering(*pcf_deps.env);
""")
insert_after("    dependencies.allocator = std::move(port_allocator);", """
    if (!relay_only)
      dependencies.ice_transport_factory =
          remote_desktop::MakeDesktopIceTransportFactory();
""")
insert_after("    webrtc::PeerConnectionInterface::RTCConfiguration rtc_config;", """
    // This setting is fixed at PeerConnection creation, before ICE selection.
    // Bound media bursts on sending peers without delaying audio or RTX.
    if (transport->transport_context_->role() == TransportRole::SERVER)
      rtc_config.pacer_burst_interval = webrtc::TimeDelta::Millis(5);
    remote_desktop::ConfigureDesktopIce(rtc_config);
    if (relay_only)
      rtc_config.type = webrtc::PeerConnectionInterface::kRelay;
""")
insert_after("      event.selected_candidate_pair.remote_candidate();", """
  peer_connection_wrapper_->Selected(local_candidate.type_name(),
                                     remote_candidate.type_name());
  remote_desktop::Status(base::StringPrintf(
      "ICE_SELECTED policy=%s local=%s remote=%s transport=%s candidate_protocol=%s",
      remote_desktop::UseRelayOnly() ? "relay" : "all",
      std::string(local_candidate.type_name()).c_str(),
      std::string(remote_candidate.type_name()).c_str(), transport_protocol.c_str(),
      std::string(local_candidate.protocol()).c_str()));
""")
insert_after('#include "remote_desktop/shared/runtime.h"',
             '\n#include "remote_desktop/shared/video_rate.h"'
             '\n#include "remote_desktop/shared/video_stats_sampler.h"')
insert_after('#include "remote_desktop/shared/runtime.h"',
             '\n#include "remote_desktop/shared/host_video.h"'
             '\n#include "remote_desktop/shared/ice_timing.h"'
             '\n#include "remote_desktop/shared/system_audio.h"')
insert_after("      : transport_(transport) {", """
    if (transport->transport_context_->role() == TransportRole::SERVER)
      video_.Attach(transport.get());""")
insert_after("  PeerConnectionWrapper& operator=(const PeerConnectionWrapper&) = delete;", """
  remote_desktop::VideoRates CurrentRates() {
    const bool relay = transport_->connection_relayed_.value_or(false);
    return video_.Rates(relay, transport_->transport_protocol_,
        transport_->transport_context_->GetTurnMaxRateKbps(),
        transport_->preferred_min_bitrate_bps_, transport_->preferred_max_bitrate_bps_);
  }

  void StopVideoStats() {
    video_stats_.Stop();
    video_.Detach();
    if (owns_video_limit_)
      remote_desktop::host_video_limit_bps.store(remote_desktop::kMaxVideoBps);
  }

  void Selected(std::string_view local, std::string_view remote) {
    video_stats_.Selected(peer_connection_.get(), local, remote);
  }

  void PathChanged(bool relay, const std::string& protocol) {
    video_.LocalPath(relay, protocol);
    if (video_.active())
      tcp_started_ = false;
    video_stats_.Rebase();
    applied_.reset();
  }

  // Do not disable an audio track, open a device or change an explicit
  // sender limit. Undo only a successful change to our system-audio sender.
  void UpdateIdleAudio() {
    using remote_desktop::IdleAudioAction;
    const bool requested = remote_desktop::system_audio_requested.load();
    if ((!video_.limit_idle_audio() || requested) && !idle_audio_sender_)
      return;
    for (const auto& sender : peer_connection_->GetSenders()) {
      if (sender->media_type() != webrtc::MediaType::AUDIO ||
          sender->id() != "system_audio")
        continue;
      auto params = sender->GetParameters();
      if (params.encodings.size() != 1)
        continue;
      auto& maximum = params.encodings.front().max_bitrate_bps;
      if (idle_audio_sender_ != sender.get() ||
          maximum != remote_desktop::kIdleAudioBps)
        idle_audio_sender_ = nullptr;
      auto action = remote_desktop::IdleAudioBudget(
          video_.limit_idle_audio() ||
              (idle_audio_sender_ && video_.retain_idle_audio_limit()),
          requested, !!idle_audio_sender_, maximum);
      if (action == IdleAudioAction::kKeep)
        return;
      const bool limit = action == IdleAudioAction::kLimit;
      maximum = limit ? std::optional(remote_desktop::kIdleAudioBps) : std::nullopt;
      const bool ok = SetSenderParameters(*sender, params);
      if (ok)
        idle_audio_sender_ = limit ? sender : nullptr;
      remote_desktop::Status(base::StringPrintf(
          "VIDEO_IDLE_AUDIO limited=%d ok=%d", int(limit), int(ok)));
      return;
    }
    idle_audio_sender_ = nullptr;
  }

  void OnVideoStats(const remote_desktop::VideoReading& reading,
                    const std::optional<remote_desktop::VideoInterval>& sample) {
    if (video_.Sample(reading, sample) || retry_rates_)
      transport_->UpdateBitrates();
    UpdateIdleAudio();
    video_.Log(remote_desktop::host_video_limit_bps.load(), !retry_rates_);
  }

  void InvalidateRates() { applied_.reset(); }

  // Sender limits and the peer-wide cap are a single budget. Do not raise
  // the encoder guard until all writes have succeeded.
  bool ApplyAdaptive() {
    if (!video_.active())
      return false;
    auto rates = CurrentRates();
    auto senders = remote_desktop::VideoSendersForUpdate(*peer_connection_);
    if (applied_ == rates && count_ == senders.size() && epoch_ == video_.epoch())
      return true;
    if (epoch_ != video_.epoch()) {
      if (epoch_)
        tcp_started_ = false;
      video_stats_.Rebase();
    }
    epoch_ = video_.epoch();
    count_ = senders.size();
    auto& guard = remote_desktop::host_video_limit_bps;
    const int previous = guard.load();
    guard.store(std::min(previous, rates.maximum));
    auto apply = [&](int cap) {
      webrtc::BitrateSettings bitrate;
      bitrate.min_bitrate_bps = 0;
      bitrate.max_bitrate_bps = cap;
      if (!tcp_started_)
        bitrate.start_bitrate_bps = std::min(cap, rates.start);
      bool ok = peer_connection_->SetBitrate(bitrate).ok();
      tcp_started_ |= ok;
      ReportPeer(bitrate, ok);
      // WebRTC allocates the shared connection budget among active SSRCs.
      // Do not reserve a minimum for paused or newly negotiated screens.
      for (const auto& sender : senders) {
        auto params = sender->GetParameters();
        bool set = !params.encodings.empty();
        for (auto& encoding : params.encodings) {
          encoding.min_bitrate_bps.reset();
          encoding.max_bitrate_bps = cap;
        }
        set = set && SetSenderParameters(*sender, params);
        remote_desktop::Status(base::StringPrintf(
            "VIDEO_SENDER_LIMIT max=%d ok=%d", cap, int(set)));
        ok &= set;
      }
      return ok;
    };
    auto result = remote_desktop::CommitBudget(previous, rates.maximum, apply);
    guard.store(result.limit);
    retry_rates_ = !result.applied;
    if (retry_rates_) {
      applied_.reset();
      video_.Failed(result.limit);
      remote_desktop::Status(base::StringPrintf(
          "VIDEO_ROLLBACK max=%d ok=%d", result.limit, int(result.restored)));
    } else {
      applied_ = rates;
    }
    return true;
  }

  void ReportPeer(const webrtc::BitrateSettings& bitrate, bool ok) {
    remote_desktop::Status(base::StringPrintf(
        "VIDEO_LIMIT relay=%d transport=%s min=%d start=%d max=%d ok=%d",
        int(transport_->connection_relayed_.value_or(false)),
        transport_->transport_protocol_.c_str(), bitrate.min_bitrate_bps.value_or(0),
        bitrate.start_bitrate_bps.value_or(0), bitrate.max_bitrate_bps.value_or(0), int(ok)));
  }

  void SetVideoRates(webrtc::BitrateSettings bitrate) {
    applied_.reset();
    retry_rates_ = false;
    const auto rates = CurrentRates();
    if (rates.start && !tcp_started_)
      bitrate.start_bitrate_bps = rates.start;
    const bool host = transport_->transport_context_->role() == TransportRole::SERVER;
    if (host) {
      owns_video_limit_ = true;
      auto& limit = remote_desktop::host_video_limit_bps;
      limit.store(std::min(limit.load(), rates.maximum));
      if (transport_->connection_relayed_.has_value())
        video_stats_.Start(peer_connection_.get(),
            base::BindRepeating(&PeerConnectionWrapper::OnVideoStats, base::Unretained(this)));
    }
    const auto result = peer_connection_->SetBitrate(bitrate);
    if (host && result.ok())
      remote_desktop::host_video_limit_bps.store(rates.maximum);
    if (result.ok())
      tcp_started_ = rates.start != 0;
    ReportPeer(bitrate, result.ok());
  }
""")
insert_after("  base::WeakPtr<WebrtcTransport> transport_;", """
  bool tcp_started_ = false;
  bool owns_video_limit_ = false;
  bool retry_rates_ = false;
  size_t count_ = 0;
  uint32_t epoch_ = 0;
  std::optional<remote_desktop::VideoRates> applied_;
  webrtc::scoped_refptr<webrtc::RtpSenderInterface> idle_audio_sender_;
  remote_desktop::HostVideo video_;
  remote_desktop::VideoStatsSampler video_stats_;""")
insert_after("  weak_factory_.InvalidateWeakPtrs();",
             "\n  peer_connection_wrapper_->StopVideoStats();")
insert_after("void WebrtcTransport::UpdateBitrates() {", """
  if (peer_connection_wrapper_->ApplyAdaptive())
    return;""")
# A recvonly transceiver also exposes a Sender. Its encoding list can be
# empty (M138) or populated even without a track. Keep the peer cap on both
# sides, but only the Host publishes video and owns Sender parameters.
insert_after("  SetPeerConnectionBitrates(min_bitrate_bps, max_bitrate_bps);", """
  if (transport_context_->role() != TransportRole::SERVER)
    return;""")
insert_after("    // caps.\n", "    peer_connection_wrapper_->InvalidateRates();\n")
# A replacement can leave the number of live screens unchanged. Invalidate
# the adaptive cache even if the previous and new limits are identical.
insert_after("  auto sender = transceiver->sender();",
             "\n  peer_connection_wrapper_->InvalidateRates();")
replace_once("""  auto senders = peer_connection()->GetSenders();
  for (const auto& sender : senders) {
    SetDefaultSenderParameters(sender);
  }""", """  for (const auto& sender : remote_desktop::VideoSendersForUpdate(*peer_connection())) {
    SetDefaultSenderParameters(sender);
  }""")
replace_once("""  auto senders = peer_connection()->GetSenders();
  for (auto& sender : senders) {
    if (sender->media_type() == webrtc::MediaType::VIDEO) {
      SetSenderBitrates(sender, min_bitrate_bps, max_bitrate_bps);
    }
  }""", """  for (const auto& sender : remote_desktop::VideoSendersForUpdate(*peer_connection())) {
    SetSenderBitrates(sender, min_bitrate_bps, max_bitrate_bps);
  }""")
# Report each video Sender separately, including a missing encoding.
replace_once("void SetSenderParameters(webrtc::RtpSenderInterface& sender,",
             "bool SetSenderParameters(webrtc::RtpSenderInterface& sender,")
replace_once('  DCHECK(result.ok()) << "SetParameters() failed: " << result.message();',
             '  return result.ok();')
replace_once("    SetSenderParameters(*sender, parameters);",
             '    if (!SetSenderParameters(*sender, parameters))\n'
             '      LOG(WARNING) << "Unable to set default sender parameters";')
start = text.index("void WebrtcTransport::SetSenderBitrates(")
end = text.index("void WebrtcTransport::RequestNegotiation()", start)
block = text[start:end]
updated = block.replace("  if (parameters.encodings.empty()) {", """
  auto report_limit = [&](bool ok) {
    remote_desktop::Status(base::StringPrintf(
        "VIDEO_SENDER_LIMIT max=%d ok=%d", max_bitrate_bps, int(ok)));
  };
  if (parameters.encodings.empty()) {
    report_limit(false);""")
if updated == block or updated.count("  SetSenderParameters(*sender, parameters);") != 1:
    raise ValueError("Review upstream sender rate updates")
replace_once(block, updated.replace("  SetSenderParameters(*sender, parameters);",
                                    "  report_limit(SetSenderParameters(*sender, parameters));"))
replace_once("  if (transport_protocol != transport_protocol_) {", """
  const bool protocol_changed = transport_protocol != transport_protocol_;
  if (protocol_changed) {""")
replace_once("  if (connection_relayed != connection_relayed_) {",
             "  peer_connection_wrapper_->PathChanged(*connection_relayed, transport_protocol);\n  if (protocol_changed || connection_relayed != connection_relayed_ || remote_desktop::HostVideo::Enabled()) {")
start = text.index("  int max_bitrate_bps = kMaxBitrateBps;")
end = text.index("  return {min_bitrate_bps, max_bitrate_bps};", start)
replace_once(text[start:end] + "  return {min_bitrate_bps, max_bitrate_bps};", """
  const auto rates = peer_connection_wrapper_->CurrentRates();
  return {rates.minimum, rates.maximum};""")
replace_once("// Global maximum bitrate set for the PeerConnection.\nconst int kMaxBitrateBps = 1e8;  // 100 Mbps.", "")
replace_once("  peer_connection()->SetBitrate(bitrate);",
             "  peer_connection_wrapper_->SetVideoRates(bitrate);")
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
    # The answerer otherwise inherits the offer's order, even if its decoder
    # factory has advertised the opposite order. Apply the complete receiver
    # capabilities (including RTX/FEC) to each video m-line on every offer.
    insert_after("void WebrtcTransport::SendAnswer() {", """
  auto codecs = peer_connection_factory()
                    ->GetRtpReceiverCapabilities(webrtc::MediaType::VIDEO)
                    .codecs;
  for (const auto& transceiver : peer_connection()->GetTransceivers()) {
    if (transceiver->media_type() == webrtc::MediaType::VIDEO) {
      auto result = transceiver->SetCodecPreferences(codecs);
      if (!result.ok())
        LOG(WARNING) << "Cannot set Viewer codec preferences: " << result.message();
    }
  }
""")
    # The upstream remoting client also requests AV1 unconditionally. Do not
    # rewrite the negotiated local answer after SetCodecPreferences.
    insert_after("  if (sdp_message.has_video() &&",
                 "\n      transport_context_->role() != TransportRole::CLIENT &&")
if "--host-codecs" in options or "--windows-h264" in options:
    insert_after("  UpdateCodecParameters(sdp_message, /*incoming=*/false);", """
  if (transport_context_->role() == TransportRole::SERVER) {
    sdp_message.SetPreferredVideoFormat(webrtc::SdpVideoFormat::H264());
    sdp_message.SetPreferredVideoFormat(webrtc::SdpVideoFormat::AV1Profile0());
  }
""")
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
# A read ending exactly at a packet boundary must also reset the offset.
# Otherwise the next read delivers every previously consumed packet again.
old = """    read_buffer_->set_offset(span.size());
  }

  return true;"""
if text.count(old) != 1:
    raise ValueError("Review upstream TURN stream buffer consumption")
text = text.replace(old, """  }
  read_buffer_->set_offset(span.size());

  return true;""")
stream_output.write_text(text, encoding="utf-8")
