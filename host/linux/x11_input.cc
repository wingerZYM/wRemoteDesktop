#include "remote_desktop/host/linux/x11_input.h"

#include <utility>

#include "base/threading/sequence_bound.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/linux/session_input_x11.h"
#include "remote_desktop/host/text_clipboard.h"
#include "remoting/proto/event.pb.h"

namespace remote_desktop {
namespace {
using remoting::protocol::ClipboardEvent;

// GTK access, including releasing selection ownership, belongs on the UI
// sequence. The input thread still handles XTest, keyboard maps and repeat.
class ClipboardWriter {
 public:
  ClipboardWriter() { clipboard_->Start(nullptr); }

  void Write(const ClipboardEvent& event) {
    clipboard_->InjectClipboardEvent(event);
  }

 private:
  std::unique_ptr<remoting::Clipboard> clipboard_ = CreateHostTextClipboard();
};

class X11Input final : public remoting::SessionInputX11 {
 public:
  X11Input(scoped_refptr<base::SingleThreadTaskRunner> input,
           scoped_refptr<base::SingleThreadTaskRunner> ui)
      : SessionInputX11(std::move(input)) {
    const auto& policy = prefs::Session();
    if (!policy.send_text() && policy.receive_text()) {
      writer_.emplace(std::move(ui));
    }
  }

  void InjectClipboardEvent(const ClipboardEvent& event) override {
    if (!prefs::Session().receive_text()) {
      return;
    }
    if (writer_) {
      writer_.AsyncCall(&ClipboardWriter::Write).WithArgs(event);
    } else {
      SessionInputX11::InjectClipboardEvent(event);
    }
  }

 private:
  base::SequenceBound<ClipboardWriter> writer_;
};
}  // namespace

std::unique_ptr<remoting::InputInjector> CreateX11Input(
    scoped_refptr<base::SingleThreadTaskRunner> input,
    scoped_refptr<base::SingleThreadTaskRunner> ui) {
  auto injector = std::make_unique<X11Input>(std::move(input), std::move(ui));
  injector->Init();
  return injector;
}
}  // namespace remote_desktop
