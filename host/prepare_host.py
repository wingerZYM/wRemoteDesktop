"""Generate project-local adaptations against the exact upstream source shape."""
from pathlib import Path
import sys

def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError("Review Chromium host changes: " + old)
    return text.replace(old, new)

def prepare_consent(source):
    # Desktop debug builds also compile ChromeOS's enterprise test hooks.
    # Keep the ChromeOS-only playback default scoped to that platform.
    source = replace(source, "  } else {\n    // Audio remoting is disabled for non-enterprise ChromeOS connections.",
                     "  } else if constexpr (BUILDFLAG(IS_CHROMEOS)) {\n    // Audio remoting is disabled for non-enterprise ChromeOS connections.")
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
    # The interaction strategy can complete after its client session has closed.
    environment = replace(environment_src.read_text(encoding="utf-8"),
                          "    if (!interaction_strategy) {",
                          "    if (!interaction_strategy || !client_session_control) {")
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


def prepare_peer(peer_src, peer_out):
    peer = replace(peer_src.read_text(encoding="utf-8"),
                   '#include "remoting/host/peer_session_impl.h"',
                   '#include "remoting/host/peer_session_impl.h"\n'
                   '#include "remote_desktop/host/session_files.h"\n'
                   '#include "remoting/protocol/webrtc_transport.h"')
    peer = ('#include "remote_desktop/host/system_audio.h"\n'
            '#include "remote_desktop/shared/system_audio.h"\n' + peer)
    peer = replace(peer, "std::unique_ptr<AudioCapturer> audio_capturer =",
                   "std::unique_ptr<protocol::AudioSource> audio_capturer =")
    peer = replace(peer, "desktop_environment_->CreateAudioCapturer()",
                   "remote_desktop::CreateSwitchableSystemAudio()")
    peer = replace(peer, "  host_capabilities_.append(protocol::kRtcLogTransferCapability);",
                   '  host_capabilities_.append(remote_desktop::kSystemAudioCapability).append(" ");\n'
                   '  host_capabilities_.append(protocol::kRtcLogTransferCapability);')
    peer = replace(peer, "      IntersectCapabilities(*client_capabilities_, host_capabilities_);",
                   "      IntersectCapabilities(*client_capabilities_, host_capabilities_);\n"
                   "  remote_desktop::SetAudioViewerAvailable(\n"
                   "      HasCapability(capabilities_, remote_desktop::kSystemAudioCapability));")
    peer = replace(peer, "host_capabilities_.append(protocol::kFileTransferCapability);",
                   """host_capabilities_.append(remote_desktop::kUploadCapability);
    host_capabilities_.append(" ").append(remote_desktop::kHostSendCapability);""")
    peer = replace(peer, """  if (HasCapability(capabilities_, protocol::kFileTransferCapability)) {
    data_channel_manager_.RegisterCreateHandlerCallback(
        kFileTransferDataChannelPrefix,
        base::BindRepeating(&PeerSessionImpl::CreateFileTransferMessageHandler,
                            base::Unretained(this)));""", """  if (HasCapability(capabilities_, remote_desktop::kUploadCapability) ||
      HasCapability(capabilities_, remote_desktop::kChatCapability)) {
    auto pause = base::BindRepeating([](base::WeakPtr<PeerSessionImpl> peer, bool paused) {
      if (!peer) return;
      if (paused) peer->input_pipeline_.input_tracker()->ReleaseAll();
      // Independent of the policy/continue-window disable_input_filter.
      peer->input_pipeline_.observing_input_filter()->set_enabled(!paused);
    }, weak_factory_.GetWeakPtr());
    auto inputs = std::make_shared<remote_desktop::HostInputPause>(std::move(pause));
    if (HasCapability(capabilities_, remote_desktop::kChatCapability)) {
      auto chat = std::make_shared<remote_desktop::HostChat>(inputs);
      data_channel_manager_.RegisterCreateHandlerCallback(remote_desktop::kChatCapability,
          base::BindRepeating(&remote_desktop::HostChat::Receive, std::move(chat)));
    }
    if (HasCapability(capabilities_, remote_desktop::kUploadCapability)) {
      remote_desktop::HostSessionFiles::OpenChannel open;
      if (HasCapability(capabilities_, remote_desktop::kHostSendCapability)) {
        open = base::BindRepeating([](base::WeakPtr<PeerSessionImpl> peer)
                                      -> std::unique_ptr<protocol::MessagePipe> {
          if (!peer || peer->is_closing_) return nullptr;
          // PeerSessionImplFactory constructs a WebrtcConnectionToClient.
          auto* transport = static_cast<protocol::WebrtcTransport*>(peer->connection_->transport());
          return transport->CreateOutgoingChannel(remote_desktop::kHostSendCapability);
        }, weak_factory_.GetWeakPtr());
      }
      auto files = std::make_shared<remote_desktop::HostSessionFiles>(
          base::BindRepeating(&remote_desktop::HostInputPause::File, inputs), std::move(open), remote_desktop::HostSessionFiles::Dialogs());
      data_channel_manager_.RegisterCreateHandlerCallback(remote_desktop::kUploadCapability,
          base::BindRepeating(&remote_desktop::HostSessionFiles::Receive, std::move(files)));
    }""")
    peer = replace(peer, "  host_capabilities_.append(protocol::kRtcLogTransferCapability);",
                   '  host_capabilities_.append(remote_desktop::kChatCapability);\n'
                   '  host_capabilities_.append(" ");\n'
                   '  host_capabilities_.append(protocol::kRtcLogTransferCapability);')
    # Native ownership/change notifications already distinguish remote writes.
    # Preserve both session policy filters, including size and input restrictions.
    peer = replace(peer, """  clipboard_echo_filter_.set_host_stub(input_injector_.get());
  clipboard_echo_filter_.set_client_stub(connection_->client_stub());""",
                   """  host_clipboard_filter_.set_clipboard_stub(input_injector_.get());
  client_clipboard_filter_.set_clipboard_stub(connection_->client_stub());""")
    peer_out.write_text(peer, encoding="utf-8")


if sys.argv[1] in ("--linux", "--mac"):
    paths = map(Path, sys.argv[2:])
    if sys.argv[1] == "--mac":
        environment, ftl, support, peer, injector, env_out, ftl_out, support_out, peer_out, injector_out = paths
        source = replace(injector.read_text(), "std::move(input_thread_task_runner), Clipboard::Create()",
                         "ui_thread_task_runner_, Clipboard::Create()")
        injector_out.parent.mkdir(exist_ok=True, parents=True)
        injector_out.write_text(use_native_clipboard(source))
    else:
        environment, ftl, support, peer, env_out, ftl_out, support_out, peer_out = paths
    prepare_session_lifetime(environment, ftl, env_out, ftl_out, branded_indicator=True)
    prepare_peer(peer, peer_out)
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

(input_src, injector_src, support_src, peer_src, environment_src, ftl_src,
 input_out, injector_out, support_out, peer_out, environment_out, ftl_out) = map(Path, sys.argv[1:])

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
injector_out.write_text(use_native_clipboard(injector_src.read_text()), encoding="utf-8")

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

prepare_peer(peer_src, peer_out)

prepare_session_lifetime(environment_src, ftl_src, environment_out, ftl_out, branded_indicator=True)
