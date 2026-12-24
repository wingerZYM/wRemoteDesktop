#include "remote_desktop/app/viewer_launcher.h"

#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/invitation.h"

namespace remote_desktop {

using l10n::Id;

ViewerLauncher::ViewerLauncher() = default;

void ViewerLauncher::ResetForHosting() {
  if (input_enabled()) {
    receipt_ = {};
    InputChanged("");
  }
}

void ViewerLauncher::InputChanged(std::string_view input) {
  if (!input_enabled()) {
    return;
  }
  valid_input_ = IsSupportCode(NormalizeSupportCode(input)) ||
                 Invitation::Parse(input).has_value();
  if (receipt_.unconfirmed())
    return;
  message_ = valid_input_ ? Id::kReadyToConnect
                          : (input.empty() ? Id::kEnterHostCode
                                           : Id::kInvalidTwelveDigits);
}

std::optional<ViewerLauncher::Attempt> ViewerLauncher::Start() {
  if (!input_enabled() || !valid_input_) {
    return std::nullopt;
  }
  receipt_ = {};
  state_ = State::kRunning;
  diagnostics::Begin(false);
  progress_ = {};
  message_ = Id::kVerifying;
  return ++attempt_;
}

void ViewerLauncher::LaunchFailed(Attempt attempt, Id reason) {
  if (state_ == State::kRunning && attempt == attempt_) {
    diagnostics::Observe("PROCESS_ERROR");
    diagnostics::End(false);
    state_ = State::kIdle;
    message_ = reason;
  }
}

bool ViewerLauncher::OnLine(Attempt attempt, std::string_view line) {
  if (state_ != State::kIdle && attempt == attempt_) {
    receipt_.Observe(line);
    if (diagnostics::Import(line)) {
      return false;
    }
    diagnostics::Observe(line);
  }
  if (state_ == State::kRunning && attempt == attempt_ &&
      progress_.connected() && line == "LOCAL_DISCONNECT") {
    return Stop();
  }
  if (state_ != State::kRunning || attempt != attempt_ ||
      !progress_.Update(line)) {
    return false;
  }
  if (progress_.connected()) {
    valid_input_ = false;
  }
  message_ = progress_.message();
  return true;
}

bool ViewerLauncher::Stop(StopReason reason) {
  if (state_ != State::kRunning) {
    return false;
  }
  diagnostics::Observe(progress_.connected() ? "LOCAL_DISCONNECT" : "CANCELED");
  state_ =
      reason == StopReason::kUser ? State::kUserStopping : State::kAborting;
  if (!progress_.failed()) {
    message_ = Id::kDisconnecting;
  }
  return true;
}

void ViewerLauncher::Finished(Attempt attempt, bool success) {
  if (state_ == State::kIdle || attempt != attempt_) {
    return;
  }
  diagnostics::End(success);
  if (receipt_.unconfirmed()) {
    message_ = Id::kSaveUnconfirmed;
  } else if (user_stopping() && !progress_.failed()) {
    message_ = progress_.connected() ? Id::kDisconnected : Id::kCanceled;
  } else {
    message_ = progress_.FinishMessage(success && !stopping());
  }
  state_ = State::kIdle;
}

bool ViewerLauncher::button_enabled() const {
  if (input_enabled()) {
    return valid_input_;
  }
  return state_ == State::kRunning && !progress_.failed();
}

Id ViewerLauncher::button_label() const {
  if (input_enabled()) {
    return Id::kConnect;
  }
  return progress_.connected() ? Id::kDisconnect : Id::kCancelConnection;
}

}  // namespace remote_desktop
