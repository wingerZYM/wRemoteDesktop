#include "remote_desktop/host/text_clipboard.h"

#include "base/functional/bind.h"
#include "remote_desktop/shared/clipboard_text.h"
#include "remote_desktop/viewer/text_clipboard.h"
#include "remoting/base/constants.h"
#include "remoting/base/util.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/clipboard_stub.h"

namespace remote_desktop {
namespace {
class HostTextClipboard final : public remoting::Clipboard {
 public:
  void Start(
      std::unique_ptr<remoting::protocol::ClipboardStub> client) override {
    client_ = std::move(client);
    clipboard_ = TextClipboard::Create(base::BindRepeating(
        &HostTextClipboard::OnCopy, base::Unretained(this)));
  }

  void InjectClipboardEvent(
      const remoting::protocol::ClipboardEvent& event) override {
    if (clipboard_ && event.mime_type() == remoting::kMimeTypeTextUtf8 &&
        event.has_data() && IsValidClipboardText(event.data())) {
      clipboard_->Write(remoting::ReplaceCrLfByLf(event.data()));
    }
  }

 private:
  void OnCopy(std::string_view text) {
    if (client_ && IsValidClipboardText(text)) {
      remoting::protocol::ClipboardEvent event;
      event.set_mime_type(remoting::kMimeTypeTextUtf8);
      event.set_data(remoting::ReplaceCrLfByLf(text));
      client_->InjectClipboardEvent(event);
    }
  }
  std::unique_ptr<remoting::protocol::ClipboardStub> client_;
  std::unique_ptr<TextClipboard> clipboard_;
};
}  // namespace

std::unique_ptr<remoting::Clipboard> CreateHostTextClipboard() {
  return std::make_unique<HostTextClipboard>();
}
}  // namespace remote_desktop
