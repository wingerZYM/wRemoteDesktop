#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "remote_desktop/app/viewer_status.h"
#include "remote_desktop/app/save_receipt.h"

namespace remote_desktop {

// Lifetime and controls of a Viewer launcher across successive session
// children. Child callbacks carry the attempt returned by Start(), including
// stop timers.
class ViewerLauncher {
 public:
  ViewerLauncher();
  using Attempt = uint64_t;

  static constexpr int kStartupTimeoutSeconds = 60;
  enum class StopReason { kUser, kSessionError };

  // Shared launchers can start a Host attempt without starting another Viewer.
  void ResetForHosting();
  void InputChanged(std::string_view input);
  std::optional<Attempt> Start();
  void LaunchFailed(Attempt attempt, l10n::Id reason = l10n::Id::kLaunchViewerError);
  bool OnLine(Attempt attempt, std::string_view line);
  bool Stop(StopReason reason = StopReason::kUser);
  void Finished(Attempt attempt, bool success);

  bool input_enabled() const { return state_ == State::kIdle; }
  bool connected() const { return progress_.connected(); }
  bool awaiting_startup(Attempt attempt) const {
    return state_ == State::kRunning && attempt == attempt_ && !progress_.has_progress();
  }
  bool button_enabled() const;
  l10n::Id button_label() const;
  const l10n::Message& message() const { return message_; }
  bool user_stopping() const { return state_ == State::kUserStopping; }
  bool stopping() const { return user_stopping() || state_ == State::kAborting; }
  bool should_force_stop(Attempt attempt) const {
    return stopping() && attempt == attempt_;
  }

 private:
  enum class State { kIdle, kRunning, kUserStopping, kAborting };
  State state_ = State::kIdle;
  SaveReceipt receipt_;
  Attempt attempt_ = 0;
  bool valid_input_ = false;
  ViewerStatus progress_;
  l10n::Message message_{l10n::Id::kEnterHostCode};
};

}  // namespace remote_desktop
