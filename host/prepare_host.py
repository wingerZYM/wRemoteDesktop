"""Generate project-local adaptations against the exact upstream source shape."""
from pathlib import Path
import sys

def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Review Chromium host changes: " + old)
    return text.replace(old, new)

def prepare_consent(source):
    source = '#include "remote_desktop/host/consent_sender.h"\n' + source
    source = replace(source, "    confirmation_dialog_proxy_ = std::make_unique", """
    auto sender = std::make_unique<remote_desktop::ConsentSender>(
        signal_strategy_.get(), SignalingAddress(connecting_jid_));
    confirmation_dialog_proxy_ = std::make_unique""")
    source = replace(source, "confirmation_dialog_factory_->Create()", "sender->MakePlatformDialog()")
    return replace(source, """base::BindOnce(&It2MeHost::OnConfirmationResult, base::Unretained(this),
                       std::move(result_callback)))""", """base::BindOnce(&It2MeHost::OnConfirmationResult, base::Unretained(this),
                       std::move(result_callback)).Then(base::OnceClosure(base::DoNothingWithBoundArgs(std::move(sender)))))""")


def prepare_session_lifetime(environment_src, ftl_src, environment_out, ftl_out, *, branded_indicator=False):
    environment_out.parent.mkdir(exist_ok=True, parents=True)
    # The asynchronous strategy can arrive after the session has closed. Do not
    # construct a desktop or start its sharing windows for an expired session.
    environment = replace(environment_src.read_text(encoding="utf-8"),
                          "        return base::WrapUnique(new It2MeDesktopEnvironment(",
                          "        if (!client_session_control || !interaction_strategy)\n"
                          "          return std::unique_ptr<It2MeDesktopEnvironment>();\n"
                          "        return base::WrapUnique(new It2MeDesktopEnvironment(")
    if branded_indicator:
        environment = '#include "remote_desktop/host/sharing_indicator.h"\n' + replace(
            environment, "HostWindow::CreateDisconnectWindow()", "CreateAssistSharingIndicator()")
        environment = replace(environment, "HostWindow::CreateContinueWindow()", "CreateAssistContinueWindow()")
    environment_out.write_text(environment, encoding="utf-8")

    # A late send failure synthesizes an error IQ using the local address. End
    # this connection's callbacks before clearing the address or notifying listeners.
    ftl = replace(ftl_src.read_text(encoding="utf-8"),
                  "    local_address_ = SignalingAddress();",
                  "    weak_factory_.InvalidateWeakPtrs();\n"
                  "    local_address_ = SignalingAddress();")
    ftl_out.write_text(ftl, encoding="utf-8")


def use_native_clipboard(injector):
    return '#include "remote_desktop/host/text_clipboard.h"\n' + replace(
        injector, "Clipboard::Create()", "remote_desktop::CreateHostTextClipboard()")


def prepare_peer(peer_src, peer_out, *, windows):
    peer = replace(peer_src.read_text(encoding="utf-8"),
                   '#include "remoting/host/client_session.h"',
                   '#include "remoting/host/client_session.h"\n'
                   '#include "remote_desktop/host/session_files.h"\n'
                   '#include "remote_desktop/app/settings/preferences.h"\n'
                   '#include "remoting/protocol/webrtc_transport.h"')
    if windows:
        # Both wRD endpoints negotiate their capabilities directly. Chromium 138's
        # optional experiment plugin probes a separate remoting_host.exe and loads
        # Media Foundation synchronously on the signaling thread before consent.
        peer = replace(peer, "  connection_->session()->AddPlugin(&host_experiment_session_plugin_);\n", "")
    peer = ('#include "remote_desktop/host/system_audio.h"\n'
            '#include "remote_desktop/shared/system_audio.h"\n' + peer)
    peer = replace(peer, "desktop_environment_->CreateAudioCapturer()",
                   "remote_desktop::CreateSwitchableSystemAudio()")
    # wRD does not record the Chromium RTC log or negotiate its download.
    peer = replace(peer, "  host_capabilities_.append(protocol::kRtcLogTransferCapability);",
                   '  host_capabilities_.append(remote_desktop::kSystemAudioCapability).append(" ");\n'
                   '  host_capabilities_.append(remote_desktop::kChatCapability);')
    peer = replace(peer, "      IntersectCapabilities(*client_capabilities_, host_capabilities_);",
                   "      IntersectCapabilities(*client_capabilities_, host_capabilities_);\n"
                   "  remote_desktop::SetAudioViewerAvailable(\n"
                   "      HasCapability(capabilities_, remote_desktop::kSystemAudioCapability));")
    peer = replace(peer, "host_capabilities_.append(protocol::kFileTransferCapability);",
                   """if (remote_desktop::prefs::Session()[remote_desktop::prefs::kFiles]) {
      host_capabilities_.append(remote_desktop::kUploadCapability);
      host_capabilities_.append(" ").append(remote_desktop::kHostSendCapability);
    }""")
    # Install before capabilities are negotiated, even for a peer without chat/files.
    peer = replace(peer, "  input_tracker_.set_input_stub(input_injector_.get());", """  input_tracker_.set_input_stub(input_injector_.get());
  auto pause = base::BindRepeating([](base::WeakPtr<ClientSession> peer, bool paused) {
    if (!peer) return;
    remote_desktop::HostInputPause::Gate(
        peer->input_tracker_, peer->observing_input_filter_, paused);
  }, weak_factory_.GetWeakPtr());
  remote_desktop::HostInputPause::Install(this, std::move(pause));""")
    peer = replace(peer, "ClientSession::~ClientSession() {", """ClientSession::~ClientSession() {
  remote_desktop::HostInputPause::Uninstall(this);""")
    peer = replace(peer, """  if (HasCapability(capabilities_, protocol::kFileTransferCapability)) {
    data_channel_manager_.RegisterCreateHandlerCallback(
        kFileTransferDataChannelPrefix,
        base::BindRepeating(&ClientSession::CreateFileTransferMessageHandler,
                            base::Unretained(this)));""", """  {
    auto inputs = remote_desktop::HostInputPause::Current();
    if (HasCapability(capabilities_, remote_desktop::kChatCapability)) {
      auto chat = std::make_shared<remote_desktop::HostChat>(inputs);
      data_channel_manager_.RegisterCreateHandlerCallback(remote_desktop::kChatCapability,
          base::BindRepeating(&remote_desktop::HostChat::Receive, std::move(chat)));
    }
    if (remote_desktop::prefs::Session()[remote_desktop::prefs::kFiles] &&
        HasCapability(capabilities_, remote_desktop::kUploadCapability)) {
      remote_desktop::HostSessionFiles::OpenChannel open;
      if (HasCapability(capabilities_, remote_desktop::kHostSendCapability)) {
        open = base::BindRepeating([](base::WeakPtr<ClientSession> peer)
                                      -> std::unique_ptr<protocol::MessagePipe> {
          if (!peer || !peer->channels_connected()) return nullptr;
          // WebrtcConnectionToClient exposes its transport through this interface in 138.
          auto* transport = static_cast<protocol::WebrtcTransport*>(
              peer->connection_->peer_connection_controls());
          return transport ? transport->CreateOutgoingChannel(remote_desktop::kHostSendCapability)
                           : nullptr;
        }, weak_factory_.GetWeakPtr());
      }
      auto files = std::make_shared<remote_desktop::HostSessionFiles>(
          base::BindRepeating(&remote_desktop::HostInputPause::File, inputs), std::move(open), remote_desktop::HostSessionFiles::Dialogs());
      data_channel_manager_.RegisterCreateHandlerCallback(remote_desktop::kUploadCapability,
          base::BindRepeating(&remote_desktop::HostSessionFiles::Receive, std::move(files)));
    }""")
    # Native ownership/change notifications already distinguish remote writes.
    # Preserve both session policy filters, including size and input restrictions.
    peer = replace(peer, """  clipboard_echo_filter_.set_host_stub(input_injector_.get());
  clipboard_echo_filter_.set_client_stub(connection_->client_stub());""",
                   """  const auto& clipboard = remote_desktop::prefs::Session();
  host_clipboard_filter_.set_clipboard_stub(
      clipboard.receive_text() ? input_injector_.get() : nullptr);
  client_clipboard_filter_.set_clipboard_stub(
      clipboard.send_text() ? connection_->client_stub() : nullptr);""")
    if "--mac" in sys.argv:
        peer = '#include "viewport_connection.h"\n' + peer
        peer = replace(peer, '  host_capabilities_.append(remote_desktop::kChatCapability);',
                       '  if (remote_desktop::ViewportEncodingEnabled())\n'
                       '    host_capabilities_.append(remote_desktop::kViewportCapability).append(" ");\n'
                       '  host_capabilities_.append(remote_desktop::kChatCapability);')
        peer = replace(peer, "  if (message.has_type()) {", """  if (message.type() == remote_desktop::kViewportCapability) {
    if (is_authenticated_ && connection_->peer_connection_controls() &&
        HasCapability(capabilities_, remote_desktop::kViewportCapability)) {
      if (auto size = remote_desktop::VideoViewport::Parse(message.data()))
        static_cast<protocol::MacViewportConnection*>(connection_.get())->SetViewport(*size);
    }
    return;
  }
  if (message.has_type()) {""")
        peer = replace(peer, "    connection_->peer_connection_controls()->SetPreferredBitrates(",
                       "    static_cast<protocol::MacViewportConnection*>(connection_.get())->SetViewerBitrates(")
        peer = replace(peer, "    target_framerate_ = video_control.target_framerate();",
                       """    target_framerate_ = video_control.target_framerate();
    if (connection_->peer_connection_controls())
      static_cast<protocol::MacViewportConnection*>(connection_.get())->SetViewportFrameRate(target_framerate_);""")
    peer = '#include "remote_desktop/shared/host_video.h"\n' + peer
    peer = replace(peer, "  host_capabilities_.append(remote_desktop::kChatCapability);",
                   """  if (remote_desktop::HostVideo::Enabled())
    host_capabilities_.append(remote_desktop::kRouteCapability).append(" ");
  host_capabilities_.append(remote_desktop::kChatCapability);""")
    apply = ("static_cast<protocol::MacViewportConnection*>(connection_.get())->SetViewerBitrates"
             if "--mac" in sys.argv else "connection_->peer_connection_controls()->SetPreferredBitrates")
    peer = replace(peer, "  if (message.has_type()) {", """  if (message.type() == remote_desktop::kRouteCapability) {
    if (channels_connected_ && connection_ &&
        HasCapability(capabilities_, remote_desktop::kRouteCapability)) {
      auto* video = remote_desktop::HostVideo::Find(connection_->peer_connection_controls());
      if (video && video->Receive(message.data())) {
        const int limit = video->downlink().limit;
        """ + apply + """(video->tcp() ? 0 : remote_desktop::kLegacyVideoMinBps,
            limit ? std::optional<int>(limit) : std::nullopt);
      }
    }
    return;
  }
  if (message.has_type()) {""")
    if "--mac" in sys.argv:
        peer = replace(peer, "  host_capabilities_.append(remote_desktop::kChatCapability);",
                       """  if (remote_desktop::HostVideo::FeedbackEnabled()) {
    host_capabilities_.append(remote_desktop::kFeedbackCapability).append(" ");
    if (remote_desktop::HostVideo::QualityEnabled() && remote_desktop::ViewportEncodingEnabled())
      host_capabilities_.append(remote_desktop::kQualityCapability).append(" ");
  }
  host_capabilities_.append(remote_desktop::kChatCapability);""")
        peer = replace(peer, "        const int limit = video->downlink().limit;", """
        auto* mac = static_cast<protocol::MacViewportConnection*>(connection_.get());
        mac->ApplyDeviceTuning(video->tuning());
        if (HasCapability(capabilities_, remote_desktop::kFeedbackCapability) &&
            HasCapability(capabilities_, remote_desktop::kQualityCapability)) {
          protocol::ExtensionMessage reply;
          reply.set_type(remote_desktop::kQualityCapability);
          reply.set_data(std::to_string(video->downlink().generation) +
                         (video->write() ? ",1" : ",0"));
          connection_->client_stub()->DeliverHostMessage(reply);
        }
        const int limit = video->downlink().limit;""")
        peer = replace(peer, "  if (message.has_type()) {", """  if (message.type() == remote_desktop::kFeedbackCapability ||
      message.type() == remote_desktop::kQualityCapability) {
    if (channels_connected_ && connection_ &&
        HasCapability(capabilities_, remote_desktop::kRouteCapability) &&
        HasCapability(capabilities_, remote_desktop::kFeedbackCapability)) {
      auto* video = remote_desktop::HostVideo::Find(connection_->peer_connection_controls());
      const bool modes = HasCapability(capabilities_, remote_desktop::kQualityCapability);
      const bool selection = message.type() == remote_desktop::kQualityCapability;
      if (video && (selection ? modes && video->ReceiveQuality(message.data())
                              : video->ReceiveFeedback(message.data(), modes)) &&
          video->write())
        static_cast<protocol::MacViewportConnection*>(connection_.get())->ApplyDeviceTuning(video->tuning());
    }
    return;
  }
  if (message.has_type()) {""")
    peer = replace(peer, "  // Boost the framerate when we see input",
                   "  ++remote_desktop::refinement_epoch;\n  // Boost the framerate when we see input")
    peer_out.write_text(peer, encoding="utf-8")


if sys.argv[1] in ("--linux", "--mac"):
    paths = map(Path, sys.argv[2:])
    if sys.argv[1] == "--linux":
        (environment, ftl, support, peer, basic, env_out, ftl_out,
         support_out, peer_out, basic_out) = paths
        basic_source = replace(basic.read_text(), "  IgnoreXServerGrabsWatchdog watchdog;",
                               "  if (remote_desktop::IsWaylandHost()) return;\n"
                               "  IgnoreXServerGrabsWatchdog watchdog;")
        basic_out.parent.mkdir(parents=True, exist_ok=True)
        basic_out.write_text('#include "remote_desktop/host/linux/host_platform.h"\n' + basic_source)
    else:
        (environment, ftl, support, peer, injector, env_out, ftl_out,
         support_out, peer_out, injector_out) = paths
        # In 138 only the clipboard is dispatched via input_thread_task_runner_.
        # Start, pasteboard access and teardown must all run on the UI sequence.
        source = replace(injector.read_text(),
                         "new Core(input_thread_task_runner, ui_thread_task_runner)",
                         "new Core(ui_thread_task_runner, ui_thread_task_runner)")
        # Windows and Linux may send only the moving axis. Protobuf returns
        # zero for an omitted delta, including ordinary pointer events.
        source = replace(source,
                         "if (event.has_wheel_delta_x() && event.has_wheel_delta_y()) {",
                         "if (event.wheel_delta_x() != 0 || event.wheel_delta_y() != 0) {")
        injector_out.parent.mkdir(exist_ok=True, parents=True)
        injector_out.write_text(use_native_clipboard(source))
    prepare_session_lifetime(environment, ftl, env_out, ftl_out, branded_indicator=True)
    prepare_peer(peer, peer_out, windows=False)
    source = replace(support.read_text(encoding="utf-8"),
                     "local_session_policies->allow_file_transfer = false;",
                     "local_session_policies->allow_file_transfer = "
                     "local_session_policies->allow_file_transfer.value_or(true);")
    if sys.argv[1] == "--linux":
        source = '#include "remote_desktop/host/linux/wayland_strategy.h"\n' + source
        source = replace(source, "          CreateDesktopInteractionStrategyFactory(",
                         "          remote_desktop::IsWaylandHost() ? "
                         "remote_desktop::CreateWaylandStrategyFactory(host_context_->ui_task_runner()) :\n"
                         "          CreateDesktopInteractionStrategyFactory(")
    support_out.write_text(prepare_consent(source), encoding="utf-8")
    sys.exit(0)

(input_src, support_src, peer_src, injector_src, environment_src, ftl_src,
 input_out, support_out, peer_out, injector_out, environment_out, ftl_out) = map(Path, sys.argv[1:])

input_out.parent.mkdir(exist_ok=True, parents=True)

# This object is linked directly; the matching member in the upstream static
# //remoting/host:common archive is then not pulled in by the linker.
source = replace(input_src.read_text(encoding="utf-8"), '#include "base/logging.h"',
                 '#include "base/logging.h"\n#include "base/command_line.h"')
source = replace(source, 'void RemoteInputFilter::LocalInputDetected() {',
                 'void RemoteInputFilter::LocalInputDetected() {\n'
                 '  if (base::CommandLine::ForCurrentProcess()->HasSwitch("simultaneous-input"))\n'
                 '    return;')
input_out.write_text(source, encoding="utf-8")

# Advertise only our consent-based upload on a normal interactive desktop.
# Preserve an explicit administrator prohibition and the upstream policy update
# path that disconnects a session when its effective policy changes.
support = replace(support_src.read_text(encoding="utf-8"), '#include "base/check.h"',
                  '#include "base/check.h"\n#include "base/process/process_info.h"')
support = replace(support, "local_session_policies->allow_file_transfer = false;",
                  """local_session_policies->allow_file_transfer =
      local_session_policies->allow_file_transfer.value_or(true) &&
      base::GetCurrentProcessIntegrityLevel() == base::MEDIUM_INTEGRITY;""")
support_out.write_text(prepare_consent(support), encoding="utf-8")

prepare_peer(peer_src, peer_out, windows=True)

injector = replace(injector_src.read_text(encoding="utf-8"),
                   '#include "remoting/host/input_injector.h"',
                   '#include "remoting/host/input_injector.h"\n'
                   '#include "remote_desktop/host/win/input_origin.h"')
# Send each axis in its own INPUT. On Windows 11 the combined flags
# drop horizontal movement even when the signed delta is nonzero.
injector = replace(injector, """      // According to MSDN, MOUSEEVENTF_HWHELL and MOUSEEVENTF_WHEEL are both
      // required for a horizontal wheel event.
      input.mi.dwFlags = MOUSEEVENTF_HWHEEL | MOUSEEVENTF_WHEEL;""",
                   "      input.mi.dwFlags = MOUSEEVENTF_HWHEEL;")
injector = replace(injector, "  input.ki.dwFlags = flags;",
                   "  input.ki.dwFlags = flags;\n"
                   "  input.ki.dwExtraInfo = remote_desktop::kRemoteInputExtraInfo;")
injector = replace(injector, "    if (SendInput(inputs.size(), inputs.data(), sizeof(INPUT))",
                   "    for (auto& input : inputs)\n"
                   "      input.mi.dwExtraInfo = remote_desktop::kRemoteInputExtraInfo;\n"
                   "    if (SendInput(inputs.size(), inputs.data(), sizeof(INPUT))")
injector_out.write_text(use_native_clipboard(injector), encoding="utf-8")

prepare_session_lifetime(environment_src, ftl_src, environment_out, ftl_out, branded_indicator=True)
