#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/viewer/session_clipboard.h"

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/clipboard_text.h"
#include "viewer_client.h"
#include "remoting/base/constants.h"
#include "remoting/base/util.h"
#include "remoting/proto/event.pb.h"

namespace remote_desktop {
namespace {
void ReportSize(const char* direction, size_t size) {
  if (base::CommandLine::ForCurrentProcess()->HasSwitch("clipboard-diagnostics"))
    Status(std::string(direction) + " " + std::to_string(size));
}

}  // namespace

SessionClipboard::SessionClipboard(remoting::RemotingClient& client)
    : client_(client) {
  client_->SetClipboardReceiver(this);
  client_->AddObserver(this);
}

SessionClipboard::~SessionClipboard() {
  clipboard_.reset();
  client_->SetClipboardReceiver(nullptr);
  client_->RemoveObserver(this);
}

void SessionClipboard::OnConnected() {
  if (!prefs::Session().send_text() && !prefs::Session().receive_text()) return;
  clipboard_ = TextClipboard::Create(
      base::BindRepeating(&SessionClipboard::OnCopy, base::Unretained(this)));
}
void SessionClipboard::OnDisconnected() { clipboard_.reset(); }
void SessionClipboard::OnConnectionFailed() { clipboard_.reset(); }

void SessionClipboard::OnCopy(std::string_view text) {
  if (!prefs::Session().send_text() || !IsValidClipboardText(text)) {
    ReportSize("CLIPBOARD_SKIPPED", text.size());
    return;
  }
  remoting::protocol::ClipboardEvent event;
  event.set_mime_type(remoting::kMimeTypeTextUtf8);
  event.set_data(remoting::ReplaceCrLfByLf(text));
  ReportSize(client_->SendClipboard(event) ? "CLIPBOARD_SENT" : "CLIPBOARD_SKIPPED",
             event.data().size());
}

void SessionClipboard::InjectClipboardEvent(
    const remoting::protocol::ClipboardEvent& event) {
  if (prefs::Session().receive_text() && clipboard_ && event.mime_type() == remoting::kMimeTypeTextUtf8 &&
      event.has_data() && IsValidClipboardText(event.data())) {
    ReportSize("CLIPBOARD_RECEIVED", event.data().size());
    clipboard_->Write(remoting::ReplaceCrLfByLf(event.data()));
  }
}

}  // namespace remote_desktop
