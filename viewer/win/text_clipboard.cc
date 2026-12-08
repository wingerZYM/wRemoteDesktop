#include "remote_desktop/viewer/text_clipboard.h"

#include <windows.h>

#include <utility>

#include "base/memory/raw_ref.h"
#include "remoting/base/constants.h"
#include "remoting/host/clipboard.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/clipboard_stub.h"

namespace remote_desktop {
namespace {

// ClipboardWin owns the hidden listener HWND and converts CF_UNICODETEXT to
// LF/UTF-8.
struct ClipboardState {
  DWORD sequence = GetClipboardSequenceNumber();
  std::string text;
  bool has_text = false;
};

class LocalCopy final : public remoting::protocol::ClipboardStub {
 public:
  LocalCopy(TextClipboard::OnCopy on_copy, ClipboardState& state)
      : on_copy_(std::move(on_copy)), state_(state) {}

  void InjectClipboardEvent(
      const remoting::protocol::ClipboardEvent& event) override {
    const DWORD sequence = GetClipboardSequenceNumber();
    if (sequence && sequence == state_->sequence) {
      return;
    }
    state_->sequence = sequence;
    state_->has_text = IsValidClipboardText(event.data());
    if (state_->has_text) {
      state_->text = event.data();
    }
    on_copy_.Run(event.data());
  }

 private:
  TextClipboard::OnCopy on_copy_;
  const raw_ref<ClipboardState> state_;
};

class WindowsClipboard final : public TextClipboard {
 public:
  explicit WindowsClipboard(OnCopy on_copy)
      : clipboard_(remoting::Clipboard::Create()) {
    clipboard_->Start(std::make_unique<LocalCopy>(std::move(on_copy), state_));
  }

  void Write(std::string_view text) override {
    // On a loopback session the Host can also observe our write to the same
    // desktop.
    const DWORD before = GetClipboardSequenceNumber();
    if (before && before == state_.sequence && state_.has_text &&
        text == state_.text) {
      return;
    }
    remoting::protocol::ClipboardEvent event;
    event.set_mime_type(remoting::kMimeTypeTextUtf8);
    event.set_data(text.data(), text.size());
    clipboard_->InjectClipboardEvent(event);
    DWORD owner_pid = 0;
    GetWindowThreadProcessId(GetClipboardOwner(), &owner_pid);
    const DWORD after = GetClipboardSequenceNumber();
    if (after != before && owner_pid == GetCurrentProcessId() &&
        IsClipboardFormatAvailable(CF_UNICODETEXT)) {
      state_.sequence = after;
      state_.text.assign(text);
      state_.has_text = true;
    }
  }

 private:
  ClipboardState state_;
  std::unique_ptr<remoting::Clipboard> clipboard_;
};
}  // namespace

std::unique_ptr<TextClipboard> TextClipboard::Create(OnCopy on_copy) {
  return std::make_unique<WindowsClipboard>(std::move(on_copy));
}
}  // namespace remote_desktop
