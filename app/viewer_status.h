#pragma once

#include "remote_desktop/app/l10n/language.h"

#include <string>
#include <string_view>

namespace remote_desktop {

// State of one Viewer child. Late progress or cleanup events cannot replace a
// more advanced phase or the specific reason the Host ended the request.
class ViewerStatus {
 public:
  bool Update(std::string_view event);
  bool has_progress() const { return failed_ || phase_ != Phase::kInitial; }
  bool failed() const { return failed_; }
  bool connected() const { return phase_ >= Phase::kConnected; }
  std::string text() const { return text_.Render(); }
  const l10n::Message& message() const { return text_; }
  l10n::Message FinishMessage(bool success) const;
  std::string Finish(bool success) const { return FinishMessage(success).Render(); }

 private:
  enum class Phase {
    kInitial,
    kRequesting,
    kWaiting,
    kAccepted,
    kConnected,
    kFrame
  };
  Phase phase_ = Phase::kInitial;
  bool failed_ = false;
  l10n::Message text_;
};
}  // namespace remote_desktop
