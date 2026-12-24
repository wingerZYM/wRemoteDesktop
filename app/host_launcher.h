#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/save_receipt.h"
#include "remote_desktop/shared/invitation.h"

namespace remote_desktop {

// One child owns each attempt. Platform launchers drive native timers and
// apply the renewal decision only after that child has exited.
class HostLauncher {
 public:
  using Attempt = uint64_t;

  enum class Platform { kLinux, kWindows, kMac };
  enum class AfterStop { kEnd, kRenew, kExpired, kSessionError };

  HostLauncher();
  explicit HostLauncher(Platform platform);
  ~HostLauncher();

  std::optional<Attempt> Start();
  void SetIdleStatus(l10n::Id reason);
  void LaunchFailed(Attempt attempt, l10n::Id reason = l10n::Id::kLaunchHostError);
  bool OnLine(Attempt attempt, std::string_view line);
  bool Stop(AfterStop after = AfterStop::kEnd);
  // Returns true when Windows should start a new child after cleanup.
  bool Finished(Attempt attempt, bool success);

  bool awaiting_claim(Attempt attempt) const {
    return state_ == State::kRunning && attempt == attempt_ && !code_.empty();
  }
  std::string ChatLabel() const;
  bool requested() const { return requested_; }
  bool can_change_audio() const { return connected_ && audio_ready_ && !audio_pending_ && !stopping(); }
  bool shares_audio() const { return connected_ && audio_on_; }
  void RequestAudioChange() { audio_pending_ = true; }
  void ReportAudioFailure() { audio_pending_ = false; status_ = l10n::Id::kAudioFailed; }
  bool connected() const { return connected_; }
  bool stopping() const { return state_ == State::kStopping; }
  bool copy_enabled() const { return !code_.empty() && !stopping() && !requested_; }
  bool button_enabled() const { return state_ != State::kStopping; }
  l10n::Id button_label() const;
  l10n::Id status() const { return status_; }
  const std::string& code() const { return code_; }
  // CHAT_READY 0 enables chat without displaying a badge.
  const std::optional<std::string>& unread() const { return unread_; }
  void DisableChat() { unread_.reset(); }
  void ShowLocalChatHint() { status_ = l10n::Id::kLocalChatKey; }
  bool should_force_stop(Attempt attempt) const {
    return state_ == State::kStopping && attempt_ == attempt;
  }

 private:
  enum class State { kIdle, kRunning, kStopping };
  const Platform platform_;
  bool audio_ready_ = false;
  bool audio_pending_ = false;
  bool audio_on_ = false;
  bool has_run_ = false;
  bool requested_ = false;
  bool connected_ = false;
  AfterStop after_stop_ = AfterStop::kEnd;
  State state_ = State::kIdle;
  SaveReceipt receipt_;
  Attempt attempt_ = 0;
  l10n::Id status_ = l10n::Id::kEmpty;
  l10n::Id failure_ = l10n::Id::kEmpty;
  std::string code_;
  std::optional<std::string> unread_;
};

}  // namespace remote_desktop
