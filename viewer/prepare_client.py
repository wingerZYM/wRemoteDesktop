"""Build a private copy of the upstream client with access to its input pipe."""
import sys
from pathlib import Path

source, output, ftl_source = map(Path, sys.argv[1:])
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
header = replace_once(header, "class RemotingClient : public SignalStrategy::Listener,",
                      "class RemotingClient : public FtlSignalStrategy::FtlListener, public SignalStrategy::Listener,")
header = '#include "remoting/signaling/ftl_signal_strategy.h"\n' + header
header = replace_once(header, "  std::string host_id_;", """  bool OnIncomingFtlMessage(const SignalingAddress& address,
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
    static_cast<protocol::ViewerConnectionToHost*>(connection_.get())->SelectDisplay(displays_.stream());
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
  if (HasCapability(capabilities.capabilities(), remote_desktop::kSystemAudioCapability)) {
    supported.emplace_back(remote_desktop::kSystemAudioCapability);
    session_audio_.AllowPlayback();
  }
  // Negotiate per-monitor streams independently of file transfer.
  if (HasCapability(capabilities.capabilities(), protocol::kMultiStreamCapability))
    supported.emplace_back(protocol::kMultiStreamCapability);
  upload_available_ = file_dialogs_ && HasCapability(capabilities.capabilities(), remote_desktop::kUploadCapability);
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
  protocol::Capabilities reply;
  reply.set_capabilities(base::JoinString(supported, " "));
  connection_->host_stub()->SetCapabilities(reply);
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
impl = replace_once(impl, "  signal_strategy_ = std::move(ftl_signal_strategy);",
                    "  ftl_signal_strategy->AddFtlListener(this);\n  signal_strategy_ = std::move(ftl_signal_strategy);")
impl = replace_once(impl, "    signal_strategy_->RemoveListener(this);",
                    "    static_cast<FtlSignalStrategy*>(signal_strategy_.get())->RemoveFtlListener(this);\n    signal_strategy_->RemoveListener(this);")
impl = replace_once(impl, "    observers_.Notify(&ClientStatusObserver::OnConnected);",
                    "    accept_consent_status_ = false;\n    observers_.Notify(&ClientStatusObserver::OnConnected);")
impl += """
namespace remoting {
bool RemotingClient::OnIncomingFtlMessage(
    const SignalingAddress& address, const ftl::ChromotingMessage& message) {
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
      static_cast<FtlSignalStrategy*>(signal_strategy_.get())->SendFtlMessage(address, std::move(receipt));
      RunQuitClosure();
    }
  }
  return true;
}
}  // namespace remoting
"""
impl = ('#include "base/task/thread_pool.h"\n'
        '#include "remote_desktop/shared/system_audio.h"\n' + impl)
impl = replace_once(impl, "  connection_->set_video_renderer(video_renderer_.get());",
                    """  connection_->set_video_renderer(video_renderer_.get());
  connection_->InitializeAudio(base::ThreadPool::CreateSingleThreadTaskRunner(
      {base::TaskPriority::USER_BLOCKING}), session_audio_.GetWeakPtr());""")
(output / "viewer_client.cc").write_text(impl)

# Upstream's probe replaces its renderer whenever any monitor's media or
# statistics channel arrives. Bind the renderer to the chosen stream even if
# media and layout arrive in the opposite order.
protocol = source.parents[1] / "protocol"
h = (protocol / "webrtc_connection_to_host.h").read_text().replace("WebrtcConnectionToHost", "ViewerConnectionToHost")
h = h.replace("REMOTING_PROTOCOL_WEBRTC_CONNECTION_TO_HOST_H_", "REMOTE_DESKTOP_VIEWER_VIEWER_CONNECTION_H_")
h = replace_once(h, "#include <memory>", "#include <map>\n#include <memory>")
h = replace_once(h, "  ViewerConnectionToHost();", "  ViewerConnectionToHost();\n  void SelectDisplay(const std::string& label);")
h = replace_once(h, "  std::unique_ptr<WebrtcVideoRendererAdapter> video_adapter_;", """  std::string selected_label_;
  std::map<std::string, webrtc::scoped_refptr<webrtc::MediaStreamInterface>> streams_;
  std::unique_ptr<WebrtcVideoRendererAdapter> video_adapter_;""")
h = replace_once(h, "  ViewerConnectionToHost();",
                 "  ViewerConnectionToHost();\n  bool SendClipboard(const ClipboardEvent& event);")
h = replace_once(h, "  ViewerConnectionToHost();", """  ViewerConnectionToHost();
  void SetFileDialogs(remote_desktop::Upload::DialogFactory dialogs) { file_dialogs_ = std::move(dialogs); }
  void OpenChat();
  void EnableFileReception() { accept_host_files_ = true; }
  bool FileTransferActive() const;
  bool StartFileUpload();
""")
h = replace_once(h, "  State state_ = INITIALIZING;", """  remote_desktop::Upload::DialogFactory file_dialogs_;
  std::unique_ptr<remote_desktop::Upload> file_transfer_;
  remote_desktop::ChatChannel chat_;
  bool accept_host_files_ = false;
  void StartFileTransfer(bool sender, std::unique_ptr<MessagePipe> pipe);
  State state_ = INITIALIZING;""")
h = '#include "remote_desktop/shared/conversation.h"\n#include "remote_desktop/shared/upload.h"\n' + h
(output / "viewer_connection.h").write_text(h)
cc = (protocol / "webrtc_connection_to_host.cc").read_text().replace("WebrtcConnectionToHost", "ViewerConnectionToHost")
cc = replace_once(cc, '"remoting/protocol/webrtc_connection_to_host.h"', '"viewer_connection.h"')
cc = replace_once(cc, """    GetOrCreateVideoAdapter(video_stream_label)
        ->SetVideoStatsChannel(std::move(pipe));""", """    if (!selected_label_.empty() && video_stream_label == selected_label_) {
      GetOrCreateVideoAdapter(video_stream_label)->SetVideoStatsChannel(std::move(pipe));
    }""")
cc = replace_once(cc, "    GetOrCreateVideoAdapter(stream->id())->SetMediaStream(stream);", """    streams_[stream->id()] = stream;
    if (stream->id() == selected_label_) {
      GetOrCreateVideoAdapter(selected_label_)->SetMediaStream(stream);
    }""")
cc = replace_once(cc, "  if (video_adapter_ && video_adapter_->label() == stream->id()) {", """  streams_.erase(stream->id());
  if (video_adapter_ && video_adapter_->label() == stream->id()) {""")
cc = replace_once(cc, "void ViewerConnectionToHost::CloseChannels() {", """void ViewerConnectionToHost::SelectDisplay(const std::string& label) {
  video_adapter_.reset();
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
(output / "viewer_connection.cc").write_text(cc)



# Intercept only the final FTL send callback, on the strategy sequence.
ftl = replace_once(ftl_source.read_text(), "std::move(callback), std::move(retry_policy));",
                   "remote_desktop::SignalingDrain::Track(std::move(callback)), std::move(retry_policy));")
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
