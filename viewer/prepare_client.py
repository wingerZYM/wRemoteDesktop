"""Build a private copy of the upstream client with access to its input pipe."""
import sys
from pathlib import Path

source, output, ftl_source = map(Path, sys.argv[1:4])
native_video = "--native-video" in sys.argv[4:]
output.mkdir(parents=True, exist_ok=True)


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Review upstream client before porting: " + old)
    return text.replace(old, new)


header = (source / "remoting_client.h").read_text()
header = replace_once(header, "  void StopSession();", """  void StopSession();
  void StopSignaling();

  void SetClipboardReceiver(protocol::ClipboardStub* receiver) {
    clipboard_receiver_ = receiver;
  }

  bool SendClipboard(const protocol::ClipboardEvent& event);

  protocol::InputStub* input() {
    return connection_ && connection_->state() == protocol::ConnectionToHost::CONNECTED
               ? connection_->input_stub() : nullptr;
  }""")
header = replace_once(header, "#include <memory>",
                      '#include <memory>\n#include "remote_desktop/viewer/display_selection.h"')
header = replace_once(header, "  void StopSession();", """  void StopSession();
  const remote_desktop::DisplaySelection& displays() const { return displays_; }
  void SelectScreen(int64_t id);
  void SetDisplayChangedCallback(base::RepeatingClosure callback) {
    display_changed_ = std::move(callback);
  }""")
header = replace_once(header, "  std::string host_id_;", """  void BindSelectedDisplay();
  remote_desktop::DisplaySelection displays_;
  base::RepeatingClosure display_changed_;
  std::string host_id_;""")
header = replace_once(header, "  std::string host_secret_;",
                      "  raw_ptr<protocol::ClipboardStub> clipboard_receiver_ = nullptr;\n"
                      "  std::string host_secret_;")
header = replace_once(header, "  void StopSession();", """  void StopSession();
  void SetFileDialogs(remote_desktop::Upload::DialogFactory dialogs) { file_dialogs_ = std::move(dialogs); }
  bool upload_available() const { return upload_available_; }
  bool CanSendFile() const;
  bool SendFile();
""")
header = replace_once(header, "  std::string host_id_;",
                      "  remote_desktop::Upload::DialogFactory file_dialogs_;\n  bool upload_available_ = false;\n  std::string host_id_;")
header = '#include "remote_desktop/shared/upload.h"\n#include "remoting/protocol/message_pipe.h"\n' + header
header = replace_once(header, "  std::string host_id_;", """  bool OnSignalStrategyIncomingMessage(const ftl::Id& sender, const std::string& registration,
                                       const ftl::ChromotingMessage& message) override;
  bool accept_consent_status_ = true;
  std::string host_id_;""")
header = '#include "build/build_config.h"\n#if BUILDFLAG(IS_WIN)\n#include "remote_desktop/viewer/win/audio_player.h"\n#else\n#include "remote_desktop/viewer/posix/audio_player.h"\n#endif\n' + header
header = replace_once(header, "  std::string host_id_;", """#if BUILDFLAG(IS_WIN)
  remote_desktop::WindowsAudioPlayer session_audio_;
#else
  remote_desktop::PosixAudioPlayer session_audio_;
#endif
  std::string host_id_;""")
header = '#include "remote_desktop/shared/video_viewport.h"\n' + header
header = replace_once(header, "  void StopSession();", """  void StopSession();
  void SetVideoViewport(remote_desktop::VideoViewport size);
#if BUILDFLAG(IS_WIN)
  bool QualityAvailable() const;
  bool FeedbackSupported() const { return feedback_supported_; }
  void PollVideoFeedback(bool visible, remote_desktop::Quality quality);
#endif""")
header = replace_once(header, "  std::unique_ptr<protocol::ConnectionToHost> connection_;",
                      """  remote_desktop::ViewportHandshake viewport_{true};
  bool viewport_supported_ = false;
#if BUILDFLAG(IS_WIN)
  bool feedback_supported_ = false;
  bool modes_supported_ = false;
  uint32_t quality_route_ = 0;
#endif
  std::unique_ptr<protocol::ConnectionToHost> connection_;""")
header = '#include "remote_desktop/shared/video_feedback.h"\n' + header
(output / "viewer_client.h").write_text(header)
impl = (source / "remoting_client.cc").read_text()
impl = replace_once(impl, '"remoting/client/common/remoting_client.h"', '"viewer_client.h"')
impl = replace_once(impl, """    connection_->Disconnect(ErrorCode::OK);
    connection_.reset();""", """    auto connection = std::move(connection_);
    connection->Disconnect(ErrorCode::OK);""")
# The session runner waits for the FTL send completions before ending signaling.
impl = replace_once(impl, """  if (signal_strategy_) {
    // Delay tearing down the signaling channel to increase the likelihood that
    // the host processes the connection state change.
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&SignalStrategy::Disconnect,
                       base::Unretained(signal_strategy_.get())),
        base::Seconds(2));
  }
  return;""", """}

void RemotingClient::StopSignaling() {
  if (signal_strategy_)
    signal_strategy_->Disconnect();""")
impl = replace_once(impl, """RemotingClient::SetVideoLayout(const protocol::VideoLayout& layout) {
  NOTIMPLEMENTED();""", """RemotingClient::SetVideoLayout(const protocol::VideoLayout& layout) {
  if (displays_.Update(layout))
    BindSelectedDisplay();
}

void RemotingClient::SelectScreen(int64_t id) {
  if (displays_.Select(id))
    BindSelectedDisplay();
}

void RemotingClient::BindSelectedDisplay() {
  if (display_changed_)
    display_changed_.Run();
  if (connection_) {
    static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->SelectDisplay(displays_.stream(), displays_.selected());
  }""")
impl = replace_once(impl, '"remoting/protocol/webrtc_connection_to_host.h"', '"viewer_connection.h"')
impl = replace_once(impl, "std::make_unique<protocol::WebrtcConnectionToHost>()",
                    "std::make_unique<protocol::ViewerConnectionToHost>()")
impl = replace_once(impl, """void RemotingClient::InjectClipboardEvent(
    const protocol::ClipboardEvent& event) {
  NOTIMPLEMENTED();""", """void RemotingClient::InjectClipboardEvent(
    const protocol::ClipboardEvent& event) {
  if (clipboard_receiver_) clipboard_receiver_->InjectClipboardEvent(event);
}

bool RemotingClient::SendClipboard(const protocol::ClipboardEvent& event) {
  return connection_ && connection_->state() == protocol::ConnectionToHost::CONNECTED &&
         static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->SendClipboard(event);""")
impl = ('#include <vector>\n#include "base/strings/string_util.h"\n'
        '#include "remoting/base/capabilities.h"\n#include "remoting/protocol/capability_names.h"\n'
        '#include "remote_desktop/shared/upload.h"\n') + impl
impl = replace_once(impl, """    const protocol::Capabilities& capabilities) {
  NOTIMPLEMENTED();""", """    const protocol::Capabilities& capabilities) {
  std::vector<std::string> supported;
  if (remote_desktop::prefs::Session()[remote_desktop::prefs::kPlayback] && HasCapability(capabilities.capabilities(), remote_desktop::kSystemAudioCapability)) {
    supported.emplace_back(remote_desktop::kSystemAudioCapability);
    session_audio_.AllowPlayback();
  }
  // A 138 Host sends per-monitor stream labels only after this negotiation.
  if (HasCapability(capabilities.capabilities(), protocol::kMultiStreamCapability))
    supported.emplace_back(protocol::kMultiStreamCapability);
  upload_available_ = remote_desktop::prefs::Session()[remote_desktop::prefs::kFiles] && file_dialogs_ && HasCapability(capabilities.capabilities(), remote_desktop::kUploadCapability);
  if (upload_available_) {
    static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->SetFileDialogs(file_dialogs_);
    supported.emplace_back(remote_desktop::kUploadCapability);
    if (HasCapability(capabilities.capabilities(), remote_desktop::kHostSendCapability)) {
      static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->EnableFileReception();
      supported.emplace_back(remote_desktop::kHostSendCapability);
    }
  }
  const bool chat = file_dialogs_ && HasCapability(capabilities.capabilities(), remote_desktop::kChatCapability);
  if (chat) supported.emplace_back(remote_desktop::kChatCapability);
  const bool route = HasCapability(capabilities.capabilities(), remote_desktop::kRouteCapability);
  if (route)
    supported.emplace_back(remote_desktop::kRouteCapability);
#if BUILDFLAG(IS_WIN)
  feedback_supported_ = route && HasCapability(capabilities.capabilities(), remote_desktop::kFeedbackCapability);
  modes_supported_ = feedback_supported_ && HasCapability(capabilities.capabilities(), remote_desktop::kQualityCapability);
  if (feedback_supported_)
    supported.emplace_back(remote_desktop::kFeedbackCapability);
  if (modes_supported_)
    supported.emplace_back(remote_desktop::kQualityCapability);
#endif
  protocol::Capabilities reply;
  reply.set_capabilities(base::JoinString(supported, " "));
  connection_->host_stub()->SetCapabilities(reply);
  if (route)
    static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->EnableRoutes();
  if (chat) static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->OpenChat();
""")
impl += """
bool remoting::RemotingClient::CanSendFile() const {
  return upload_available_ && connection_ && connection_->state() == protocol::ConnectionToHost::CONNECTED &&
         !static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->FileTransferActive();
}
bool remoting::RemotingClient::SendFile() {
  return CanSendFile() && static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->StartFileUpload();
}
"""
impl = '#include "remote_desktop/shared/consent_status.h"\n#include "remote_desktop/shared/runtime.h"\n#include "remoting/proto/ftl/v1/chromoting_message.pb.h"\n#include "remoting/proto/ftl/v1/ftl_messages.pb.h"\n' + impl
impl = replace_once(impl, "    observers_.Notify(&ClientStatusObserver::OnConnected);",
                    "    accept_consent_status_ = false;\n    observers_.Notify(&ClientStatusObserver::OnConnected);")
impl += """
namespace remoting {
bool RemotingClient::OnSignalStrategyIncomingMessage(
    const ftl::Id& sender, const std::string& registration,
    const ftl::ChromotingMessage& message) {
  const auto address = SignalingAddress::CreateFtlSignalingAddress(sender.id(), registration);
  if (!message.has_xmpp() || !chrome_os_host_ ||
      address.id() != NormalizeSignalingId(chrome_os_host_->ftl_id()))
    return false;
  auto code = remote_desktop::ReadConsentStanza(message.xmpp().stanza());
  if (code.empty())
    return false;
  if (accept_consent_status_) {
    remote_desktop::Status(code);
    if (code != "CONSENT_REQUIRED" && code != "CONSENT_ACCEPTED") {
      accept_consent_status_ = false;
      ftl::ChromotingMessage receipt;
      receipt.mutable_xmpp()->set_stanza(remote_desktop::kConsentReceipt);
      signal_strategy_->SendMessage(address, receipt);
      RunQuitClosure();
    }
  }
  return true;
}
}  // namespace remoting
"""
impl = ('#include "remote_desktop/app/settings/preferences.h"\n'
        '#include "base/task/thread_pool.h"\n'
        '#include "remote_desktop/shared/system_audio.h"\n' + impl)
impl = replace_once(impl, "  connection_->set_video_renderer(video_renderer_.get());",
                    """  connection_->set_video_renderer(video_renderer_.get());
  connection_->InitializeAudio(base::ThreadPool::CreateSingleThreadTaskRunner(
      {base::TaskPriority::USER_BLOCKING}), session_audio_.GetWeakPtr());""")
impl = replace_once(impl, "  connection_->Connect(std::move(session),", """  if (viewport_.size.valid())
    session->AddPlugin(&viewport_);
  connection_->Connect(std::move(session),""")
impl = replace_once(impl, "  protocol::Capabilities reply;", """  viewport_supported_ = viewport_.size.valid() &&
      HasCapability(capabilities.capabilities(), remote_desktop::kViewportCapability);
  if (viewport_supported_)
    supported.emplace_back(remote_desktop::kViewportCapability);
  protocol::Capabilities reply;""")
impl = replace_once(impl, "  connection_->host_stub()->SetCapabilities(reply);", """  connection_->host_stub()->SetCapabilities(reply);
  if (viewport_supported_)
    SetVideoViewport(viewport_.size);""")
impl += """
void remoting::RemotingClient::SetVideoViewport(remote_desktop::VideoViewport size) {
  if (!size.valid())
    return;
  viewport_.size = size;
  if (viewport_supported_ && connection_ && connection_->host_stub()) {
    protocol::ExtensionMessage request;
    request.set_type(remote_desktop::kViewportCapability);
    request.set_data(size.Serialize());
    connection_->host_stub()->DeliverClientMessage(request);
  }
}
"""
impl = replace_once(impl, """namespace {
constexpr std::int32_t kMinBitrateBps = 10485760;
}""", "")
impl = replace_once(impl, """    protocol::PeerConnectionParameters peer_connection_params;
    peer_connection_params.set_preferred_min_bitrate_bps(kMinBitrateBps);
    connection_->host_stub()->ControlPeerConnection(peer_connection_params);""",
    "    static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->SendVideoRates();")
impl = replace_once(impl, """void RemotingClient::DeliverHostMessage(
    const protocol::ExtensionMessage& message) {
  NOTIMPLEMENTED();""", """void RemotingClient::DeliverHostMessage(
    const protocol::ExtensionMessage& message) {
#if BUILDFLAG(IS_WIN)
  if (modes_supported_ && connection_ && message.type() == remote_desktop::kQualityCapability) {
    auto ack = remote_desktop::ParseFields<2>(message.data());
    auto* viewer = static_cast<protocol::ViewerConnectionToHost*>(connection_.get());
    if (ack && (*ack)[0] == viewer->RouteGeneration() && (*ack)[1] <= 1)
      quality_route_ = (*ack)[1] ? (*ack)[0] : 0;
  }
#endif""")
impl += """
#if BUILDFLAG(IS_WIN)
bool remoting::RemotingClient::QualityAvailable() const {
  return modes_supported_ && connection_ && quality_route_ &&
      static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->RouteGeneration() == quality_route_;
}
void remoting::RemotingClient::PollVideoFeedback(bool visible, remote_desktop::Quality quality) {
  if (connection_ && feedback_supported_)
    static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->PollFeedback(
        visible, quality, QualityAvailable());
}
#endif
"""
(output / "viewer_client.cc").write_text(impl)

# Upstream's probe replaces its renderer whenever any monitor's media or
# statistics channel arrives. Bind the renderer to the chosen stream even if
# media and layout arrive in the opposite order.
protocol = source.parents[1] / "protocol"
# Keep the upstream event channel and timestamp unchanged. Record its exact
# local timestamp after classification, never the key, text or coordinates.
def adapt_dispatcher(text):
    return text.replace("ClientEventDispatcher", "ViewerEventDispatcher").replace(
        '"remoting/protocol/client_event_dispatcher.h"', '"viewer_event_dispatcher.h"')


dispatcher_h = adapt_dispatcher((protocol / "client_event_dispatcher.h").read_text())
(output / "viewer_event_dispatcher.h").write_text(dispatcher_h.replace(
    "REMOTING_PROTOCOL_CLIENT_EVENT_DISPATCHER_H_", "WRD_VIEWER_EVENT_DISPATCHER_H_"))
dispatcher = adapt_dispatcher((protocol / "client_event_dispatcher.cc").read_text())
dispatcher = replace_once(dispatcher, "  message.mutable_key_event()->CopyFrom(event);", """
  message.mutable_key_event()->CopyFrom(event);
  remote_desktop::diagnostics::InputSent(
      remote_desktop::diagnostics::InputKind::kKey,
      base::TimeTicks::FromInternalValue(message.timestamp()));""")
dispatcher = replace_once(dispatcher, "  message.mutable_mouse_event()->CopyFrom(event);", """
  message.mutable_mouse_event()->CopyFrom(event);
  using remote_desktop::diagnostics::InputKind;
  const bool wheel = event.has_wheel_delta_x() || event.has_wheel_delta_y() ||
                     event.has_wheel_ticks_x() || event.has_wheel_ticks_y();
  remote_desktop::diagnostics::InputSent(
      event.has_button() ? InputKind::kClick :
      wheel ? InputKind::kWheel : InputKind::kMove,
      base::TimeTicks::FromInternalValue(message.timestamp()));""")
(output / "viewer_event_dispatcher.cc").write_text(
    '#include "remote_desktop/shared/diagnostics.h"\n' + dispatcher)

# Opus may switch between mono and stereo within a single track. The 138
# adapter rejects mono before the platform player can handle it.
sink_name = "WebrtcAudioSinkAdapter"
viewer_sink = "ViewerAudioSinkAdapter"
sink_header = (protocol / "webrtc_audio_sink_adapter.h").read_text()
sink_header = sink_header.replace(sink_name, viewer_sink).replace(
    "REMOTING_PROTOCOL_WEBRTC_AUDIO_SINK_ADAPTER_H_", "REMOTE_DESKTOP_VIEWER_AUDIO_SINK_H_")
(output / "viewer_audio_sink.h").write_text(sink_header)
sink = (protocol / "webrtc_audio_sink_adapter.cc").read_text().replace(sink_name, viewer_sink)
sink = replace_once(sink, '"remoting/protocol/webrtc_audio_sink_adapter.h"', '"viewer_audio_sink.h"')
sink = replace_once(sink, "if (number_of_channels != 2)", "if (number_of_channels != 1 && number_of_channels != 2)")
sink = replace_once(sink, "audio_packet->set_channels(AudioPacket::CHANNELS_STEREO);",
                    "audio_packet->set_channels(number_of_channels == 1 ? AudioPacket::CHANNELS_MONO\n"
                    "                                                   : AudioPacket::CHANNELS_STEREO);")
(output / "viewer_audio_sink.cc").write_text(sink)
h = (protocol / "webrtc_connection_to_host.h").read_text().replace("WebrtcConnectionToHost", "ViewerConnectionToHost")
h = h.replace("REMOTING_PROTOCOL_WEBRTC_CONNECTION_TO_HOST_H_", "REMOTE_DESKTOP_VIEWER_VIEWER_CONNECTION_H_")
h = replace_once(h, "#include <memory>", "#include <map>\n#include <memory>")
h = replace_once(h, "  ViewerConnectionToHost();", "  ViewerConnectionToHost();\n  void SelectDisplay(const std::string& label, std::optional<int64_t> screen);")
h = replace_once(h, "  std::unique_ptr<WebrtcVideoRendererAdapter> video_adapter_;", """  std::string selected_label_;
  remote_desktop::ViewerVideoStats video_stats_;
  std::map<std::string, webrtc::scoped_refptr<webrtc::MediaStreamInterface>> streams_;
  std::unique_ptr<WebrtcVideoRendererAdapter> video_adapter_;""")
h = replace_once(h, "  ViewerConnectionToHost();",
                 "  ViewerConnectionToHost();\n  bool SendClipboard(const ClipboardEvent& event);")
h = replace_once(h, "  ViewerConnectionToHost();", """  ViewerConnectionToHost();
  void SetFileDialogs(remote_desktop::Upload::DialogFactory dialogs) { file_dialogs_ = std::move(dialogs); }
  void OpenChat();
  void EnableRoutes();
#if BUILDFLAG(IS_WIN)
  uint32_t RouteGeneration() const { return downlink_.generation; }
  void PollFeedback(bool visible, remote_desktop::Quality quality, bool modes);
#endif
  void SendVideoRates();
  void EnableFileReception() { accept_host_files_ = true; }
  bool FileTransferActive() const;
  bool StartFileUpload();
""")
h = replace_once(h, "  State state_ = INITIALIZING;", """  remote_desktop::Upload::DialogFactory file_dialogs_;
  std::unique_ptr<remote_desktop::Upload> file_transfer_;
  remote_desktop::ChatChannel chat_;
  bool accept_host_files_ = false;
  scoped_refptr<TransportContext> route_context_;
  remote_desktop::Downlink downlink_;
  bool route_enabled_ = false;
  base::OneShotTimer route_timer_;
  base::TimeTicks sent_at_;
#if BUILDFLAG(IS_WIN)
  remote_desktop::ViewerFeedback feedback_;
#endif
  void StartFileTransfer(bool sender, std::unique_ptr<MessagePipe> pipe);
  State state_ = INITIALIZING;""")
h = '#include "remote_desktop/shared/conversation.h"\n#include "remote_desktop/shared/upload.h"\n' + h
h = '#include "build/build_config.h"\n#if BUILDFLAG(IS_WIN)\n#include "remote_desktop/viewer/win/video_feedback.h"\n#endif\n' + h
h = '#include "remote_desktop/shared/adaptive_video.h"\n#include "base/timer/timer.h"\n' + h
h = '#include "remote_desktop/viewer/video_stats.h"\n' + h
h = h.replace("WebrtcVideoRendererAdapter", "ViewerVideoAdapter")
h = adapt_dispatcher(h)
(output / "viewer_connection.h").write_text(h.replace(sink_name, viewer_sink))
cc = (protocol / "webrtc_connection_to_host.cc").read_text().replace("WebrtcConnectionToHost", "ViewerConnectionToHost")
cc = replace_once(cc, '"remoting/protocol/webrtc_connection_to_host.h"', '"viewer_connection.h"')
cc = '#include "base/command_line.h"\n#include "base/strings/string_number_conversions.h"\n' + cc
cc = '#include "remote_desktop/shared/video_rate.h"\n#include "remoting/proto/control.pb.h"\n' + cc
cc = replace_once(cc, "  transport_ = std::make_unique<WebrtcTransport>(",
                  "  route_context_ = transport_context;\n  transport_ = std::make_unique<WebrtcTransport>(")
cc = replace_once(cc, "    const TransportRoute& route) {}", """    const TransportRoute& route) {
  const auto previous = downlink_.path;
  ++downlink_.generation;
#if BUILDFLAG(IS_WIN)
  feedback_.Reset();
#endif
  downlink_.path = remote_desktop::PathOf(route.type == TransportRoute::RELAY,
                                          transport_->transport_protocol());
  if (route_enabled_) {
    SendVideoRates();
    return;
  }
  if (previous != downlink_.path && state_ == CONNECTED && host_stub())
    SendVideoRates();
}

#if BUILDFLAG(IS_WIN)
void ViewerConnectionToHost::PollFeedback(bool visible, remote_desktop::Quality quality, bool modes) {
  if (!route_enabled_ || state_ != CONNECTED || !host_stub() || !transport_)
    return;
  auto selected = streams_.find(selected_label_);
  if (selected == streams_.end())
    return;
  auto tracks = selected->second->GetVideoTracks();
  if (tracks.size() != 1)
    return;
  // Do not delay a menu selection behind the next complete stats interval.
  // The regular report still carries the mode for older peers and retries.
  if (!modes) {
    quality = remote_desktop::Quality::kAuto;
  } else if (auto mode = feedback_.QualityChange(tracks.front()->id(), downlink_.generation,
                                                 visible, quality)) {
    ExtensionMessage msg;
    msg.set_type(remote_desktop::kQualityCapability);
    msg.set_data(*mode);
    host_stub()->DeliverClientMessage(msg);
  }
  feedback_.Poll(transport_->peer_connection(), tracks.front()->id(), downlink_.generation,
      visible, quality, base::BindOnce([](ViewerConnectionToHost* self, std::string wire) {
        if (!self->host_stub() || self->state_ != CONNECTED)
          return;
        ExtensionMessage msg;
        msg.set_type(remote_desktop::kFeedbackCapability);
        msg.set_data(std::move(wire));
        self->host_stub()->DeliverClientMessage(msg);
      }, base::Unretained(this)));
}
#endif

void ViewerConnectionToHost::EnableRoutes() {
  route_enabled_ = true;
  SendVideoRates();
}

void ViewerConnectionToHost::SendVideoRates() {
  // The standard control channel also supports a maximum. Do not require
  // either peer to opt in to experimental adaptive routing to honor it.
  int limit = 0;
  if (base::StringToInt(base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "wrd-video-receive-bps"), &limit) && limit >= 1000 && limit <= remote_desktop::kMaxVideoBps)
    downlink_.limit = limit;
  if (route_enabled_) {
    if (!downlink_.generation || state_ != CONNECTED || !host_stub())
      return;
    const auto now = base::TimeTicks::Now();
    const auto due = sent_at_ + base::Milliseconds(250);
    if (!sent_at_.is_null() && due > now) {
      route_timer_.Start(FROM_HERE, due-now, this, &ViewerConnectionToHost::SendVideoRates);
      return;
    }
    route_timer_.Stop();
    sent_at_ = now;
    ExtensionMessage request;
    request.set_type(remote_desktop::kRouteCapability);
    request.set_data(downlink_.Serialize());
    host_stub()->DeliverClientMessage(request);
    return;
  }
  PeerConnectionParameters rates;
  const bool tcp = remote_desktop::StreamRelay(downlink_.path);
  const bool relay = tcp || downlink_.path == remote_desktop::VideoPath::kUdp;
  rates.set_preferred_min_bitrate_bps(tcp ? 0 : remote_desktop::kLegacyVideoMinBps);
  const int cap = remote_desktop::ViewerReceiveLimit(
      relay, tcp, relay ? route_context_->GetTurnMaxRateKbps() : 0, downlink_.limit);
  if (cap)
    rates.set_preferred_max_bitrate_bps(cap);
  host_stub()->ControlPeerConnection(rates);
}""")
cc = replace_once(cc, """    GetOrCreateVideoAdapter(video_stream_label)
        ->SetVideoStatsChannel(std::move(pipe));""", """    video_stats_.Open(video_stream_label, std::move(pipe));""")
cc = replace_once(cc, "        std::make_unique<WebrtcVideoRendererAdapter>(label, video_renderer_);", """
        std::make_unique<WebrtcVideoRendererAdapter>(label, video_renderer_);
    video_adapter_->BindVideoStats(&video_stats_);""")
cc = replace_once(cc, "    GetOrCreateVideoAdapter(stream->id())->SetMediaStream(stream);", """    streams_[stream->id()] = stream;
    if (stream->id() == selected_label_) {
      GetOrCreateVideoAdapter(selected_label_)->SetMediaStream(stream);
    }""")
cc = replace_once(cc, "  if (video_adapter_ && video_adapter_->label() == stream->id()) {", """  streams_.erase(stream->id());
  if (video_adapter_ && video_adapter_->label() == stream->id()) {""")
cc = replace_once(cc, "void ViewerConnectionToHost::CloseChannels() {", """void ViewerConnectionToHost::SelectDisplay(
    const std::string& label, std::optional<int64_t> screen) {
  video_stats_.Select(label, screen);
  video_adapter_.reset();
#if BUILDFLAG(IS_WIN)
  feedback_.Reset();
#endif
  selected_label_ = label;
  auto it = streams_.find(label);
  if (it != streams_.end()) {
    GetOrCreateVideoAdapter(label)->SetMediaStream(it->second);
  }
}

void ViewerConnectionToHost::CloseChannels() {""")
cc = '#include "remoting/proto/internal.pb.h"\n#include "third_party/webrtc/api/sctp_transport_interface.h"\n' + cc
cc = replace_once(cc, "void ViewerConnectionToHost::CloseChannels() {", """bool ViewerConnectionToHost::SendClipboard(const ClipboardEvent& event) {
  auto sctp = transport_->peer_connection()->GetSctpTransport();
  auto limit = sctp ? sctp->Information().MaxMessageSize() : std::nullopt;
  ControlMessage message;
  message.mutable_clipboard_event()->CopyFrom(event);
  if (message.ByteSizeLong() > (limit && *limit > 0 ? *limit : 64 * 1024))
    return false;
  clipboard_forwarder()->InjectClipboardEvent(event);
  return true;
}

void ViewerConnectionToHost::CloseChannels() {""")
cc = replace_once(cc, "  clipboard_forwarder_.set_clipboard_stub(nullptr);",
                  """  accept_host_files_ = false;
  chat_.Close();
  file_transfer_.reset();
  clipboard_forwarder_.set_clipboard_stub(nullptr);""")
cc = replace_once(cc, "  if (!control_dispatcher_) {", """  if (name == remote_desktop::kHostSendCapability) {
    if (accept_host_files_ && state_ == CONNECTED && !FileTransferActive())
      StartFileTransfer(false, std::move(pipe));
    return;
  }
  if (!control_dispatcher_) {""")
cc = '#include "remote_desktop/shared/upload.h"\n' + cc
cc += """
namespace remoting::protocol {
void ViewerConnectionToHost::OpenChat() {
  chat_.Attach(remote_desktop::kChatCapability,
               transport_->CreateOutgoingChannel(remote_desktop::kChatCapability));
}
bool ViewerConnectionToHost::FileTransferActive() const {
  return file_transfer_ && file_transfer_->active();
}
bool ViewerConnectionToHost::StartFileUpload() {
  auto pipe = transport_->CreateOutgoingChannel(remote_desktop::kUploadCapability);
  if (!pipe) return false;
  StartFileTransfer(true, std::move(pipe));
  return true;
}
void ViewerConnectionToHost::StartFileTransfer(bool sender, std::unique_ptr<MessagePipe> pipe) {
  file_transfer_ = std::make_unique<remote_desktop::Upload>(
      sender, base::RepeatingCallback<void(bool)>(), file_dialogs_);
  file_transfer_->Attach(std::move(pipe));
}
}  // namespace remoting::protocol
"""
cc = replace_once(cc, '"remoting/protocol/webrtc_audio_sink_adapter.h"', '"viewer_audio_sink.h"')

cc = replace_once(cc, "void ViewerConnectionToHost::CloseChannels() {", """void ViewerConnectionToHost::CloseChannels() {
  route_timer_.Stop();
  video_stats_.Close();
#if BUILDFLAG(IS_WIN)
  feedback_.Reset();
#endif
  route_enabled_ = false;""")
# Keep Chromium's per-renderer RTP matching, but keep the Host's single
# dispatcher alive independently of media arrival and display changes.
def adapt_video(text):
    return text.replace("WebrtcVideoRendererAdapter", "ViewerVideoAdapter").replace(
        '"remoting/protocol/webrtc_video_renderer_adapter.h"', '"viewer_video_adapter.h"')


cc = adapt_video(cc)
vheader = adapt_video((protocol / "webrtc_video_renderer_adapter.h").read_text())
vheader = '#include "remote_desktop/viewer/video_stats.h"\n' + vheader
vheader = replace_once(vheader, "void SetVideoStatsChannel(std::unique_ptr<MessagePipe> message_pipe);",
                       "void BindVideoStats(remote_desktop::ViewerVideoStats* channel);")
vheader = replace_once(vheader, "std::unique_ptr<ClientVideoStatsDispatcher> video_stats_dispatcher_;",
                       "raw_ptr<remote_desktop::ViewerVideoStats> video_stats_dispatcher_ = nullptr;")
(output / "viewer_video_adapter.h").write_text(vheader.replace(
    "REMOTING_PROTOCOL_WEBRTC_VIDEO_RENDERER_ADAPTER_H_", "WRD_VIEWER_VIDEO_ADAPTER_H_"))
video = adapt_video((protocol / "webrtc_video_renderer_adapter.cc").read_text())
video = replace_once(video, """void ViewerVideoAdapter::SetVideoStatsChannel(
    std::unique_ptr<MessagePipe> message_pipe) {
  // Expect that the host also creates video_stats data channel.
  video_stats_dispatcher_ =
      std::make_unique<ClientVideoStatsDispatcher>(label_, this);
  video_stats_dispatcher_->Init(std::move(message_pipe), this);
}""", """void ViewerVideoAdapter::BindVideoStats(
    remote_desktop::ViewerVideoStats* channel) {
  video_stats_dispatcher_ = channel;
  channel->Bind(weak_factory_.GetWeakPtr());
}""")
# A burst of unmatched frames must not shut down stats for the whole session.
for side in ("host", "client"):
    queue = side + "_stats_queue_"
    start = video.index("    if (" + queue + ".size() > kMaxQueuedStats)")
    end = video.index("    " + queue + ".emplace_back", start)
    video = replace_once(video, video[start:end],
                         f"    if ({queue}.size() >= kMaxQueuedStats) {{\n"
                         f"      {queue}.pop_front();\n    }}\n")
if native_video:
    # Skip the CPU conversion and task hop only for our D3D11 decoder buffers.
    video = '#include "remote_desktop/viewer/win/h264/native_frame.h"\n' + video
    video = replace_once(video, "  stats->time_received = time_received;", """
  stats->time_received = time_received;
  if (auto native = remote_desktop::NativeFrame::Wrap(*frame)) {
    DrawFrame(rtp_timestamp, std::move(stats), std::move(native));
    return;
  }""")
(output / "viewer_video_adapter.cc").write_text(video)
cc = adapt_dispatcher(cc)
(output / "viewer_connection.cc").write_text(cc.replace(sink_name, viewer_sink))



# Intercept only the final FTL send callback, on the strategy sequence.
ftl = replace_once(ftl_source.read_text(), "message, std::move(callback));",
                   "message, remote_desktop::SignalingDrain::Track(std::move(callback)));")
(output / "viewer_ftl_signal_strategy.cc").write_text(
    '#include "remote_desktop/viewer/signaling_drain.h"\n' + ftl)

# WebRTC already reports Host capture/encode timing and byte counts. Keep its
# matching of RTP timestamps; only provide the previously absent consumer.
wrapper = (source / "frame_consumer_wrapper.cc").read_text()
wrapper = '#include "remote_desktop/shared/diagnostics.h"\n#include "remoting/protocol/frame_stats.h"\n#include "base/no_destructor.h"\n' + wrapper
wrapper = replace_once(wrapper, '  return nullptr;\n}\n\n}  // namespace remoting', '''  class Stats final : public protocol::FrameStatsConsumer {
   public:
    void OnVideoFrameStats(const protocol::FrameStats& stats) override {
      const auto& h = stats.host_stats;
      if (h.frame_size > 0 && !h.latest_event_timestamp.is_null()) {
        remote_desktop::diagnostics::InputEcho(
            h.latest_event_timestamp, stats.client_stats.time_decoded,
            stats.client_stats.time_rendered, h.capture_pending_delay);
      }
      remote_desktop::diagnostics::VideoTiming(h.frame_size,
          h.rtt_estimate.InMillisecondsF(), h.capture_delay.InMillisecondsF(),
          h.encode_delay.InMillisecondsF());
    }
  };
  static base::NoDestructor<Stats> stats;
  return stats.get();
}

}  // namespace remoting''')
(output / "viewer_frame_consumer.cc").write_text(wrapper)
