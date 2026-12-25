#include "remote_desktop/app/host_launcher.h"

#include "build/build_config.h"
#include "remote_desktop/shared/diagnostics.h"

namespace remote_desktop {

using l10n::Id;
using Platform = HostLauncher::Platform;

namespace {
Id Failure(std::string_view line, Platform platform) {
  if (line == "NO_DESKTOP" || line == "PERMISSIONS_REQUIRED") {
    if (platform == Platform::kMac) {
      return Id::kMacNoDesktop;
    }
    if (platform == Platform::kLinux) {
      return line == "NO_DESKTOP" ? Id::kLinuxNoDesktop : Id::kPortalPermission;
    }
  }
  if (platform == Platform::kLinux && line == "DISPLAY_BUSY") {
    return Id::kBusy;
  }
  if (platform == Platform::kLinux && line == "CONSENT_ERROR") {
    return Id::kPortalError;
  }
  static constexpr struct {
    std::string_view event;
    Id reason;
  } reasons[] = {
      {"CONSENT_DECLINED", Id::kDeclined},
      {"CONSENT_TIMEOUT", Id::kTimedOut},
      {"CONFIG_ERROR", Id::kMissingConfig},
      {"CERT_INVALID", Id::kInvalidCert},
      {"ADMISSION_DENIED", Id::kHostAdmissionDenied},
      {"CAPACITY_FULL", Id::kSignalingFull},
      {"PIN_MISMATCH", Id::kPinMismatch},
      {"RATE_LIMIT", Id::kRateLimited},
      {"UNREACHABLE", Id::kUnreachable},
      {"HOST_ERROR", Id::kGetNewCode},
      {"CODE_UNAVAILABLE", Id::kHostInvalidCode},
      {"INVALID", Id::kHostInvalidCode},
  };
  for (const auto& reason : reasons) {
    if (line == reason.event) {
      return reason.reason;
    }
  }
  return Id::kEmpty;
}
}  // namespace

HostLauncher::HostLauncher()
#if BUILDFLAG(IS_WIN)
    : HostLauncher(Platform::kWindows) {}
#elif BUILDFLAG(IS_MAC)
    : HostLauncher(Platform::kMac) {}
#else
    : HostLauncher(Platform::kLinux) {}
#endif

HostLauncher::HostLauncher(Platform platform) : platform_(platform) {}
HostLauncher::~HostLauncher() = default;

std::optional<HostLauncher::Attempt> HostLauncher::Start() {
  if (state_ != State::kIdle) {
    return std::nullopt;
  }
  audio_ready_ = audio_on_ = audio_pending_ = false;
  diagnostics::Begin(true);
  receipt_ = {};
  state_ = State::kRunning;
  failure_ = Id::kEmpty;
  status_ = Id::kGettingCode;
  return ++attempt_;
}

void HostLauncher::SetIdleStatus(Id reason) {
  if (state_ == State::kIdle) {
    status_ = reason;
  }
}

void HostLauncher::LaunchFailed(Attempt attempt, Id reason) {
  if (state_ == State::kRunning && attempt_ == attempt) {
    diagnostics::Observe("PROCESS_ERROR");
    diagnostics::End(false);
    state_ = State::kIdle;
    status_ = reason;
  }
}

bool HostLauncher::OnLine(Attempt attempt, std::string_view line) {
  if (state_ == State::kIdle || attempt != attempt_) {
    return false;
  }
  receipt_.Observe(line);
  // The child flushes the final interval after Stop(). Keep it without
  // letting late status lines change the UI or revive the previous code.
  if (diagnostics::Import(line) || state_ != State::kRunning) {
    return false;
  }
  diagnostics::Observe(line);
  const Id reason = Failure(line, platform_);
  if (reason != Id::kEmpty) {
    if (failure_ == Id::kEmpty ||
        (line != "HOST_ERROR" && line != "UNREACHABLE")) {
      failure_ = reason;
    }
    status_ = failure_;
    connected_ = false;
    code_.clear();
    DisableChat();
    return true;
  }
  if (failure_ != Id::kEmpty) {
    return false;
  }
  if (line.starts_with("READY ") && IsSupportCode(line.substr(6))) {
    // A child publishes exactly one single-use code. Late or repeated READY
    // must not extend its lifetime or restore a consumed code.
    if (requested_ || !code_.empty()) {
      return false;
    }
    code_ = line.substr(6);
    status_ = Id::kCodeExpires;
  } else if (line == "CONNECTING" || line == "CONSENT_REQUIRED" ||
             line == "CONSENT_ACCEPTED" || line == "CONNECTED") {
    requested_ = true;
    code_.clear();
    if (line == "CONNECTED") {
      connected_ = true;
      status_ = Id::kSharing;
    } else if (!connected_) {
      status_ =
          line == "CONSENT_ACCEPTED" ? Id::kLocalApproved : Id::kLocalRequest;
    }
  } else if (line == "AUDIO_READY") {
    audio_ready_ = true;
  } else if (line == "AUDIO_UNAVAILABLE") {
    audio_ready_ = audio_on_ = audio_pending_ = false;
  } else if (line == "AUDIO_ON" || line == "AUDIO_OFF" ||
             line == "AUDIO_ERROR") {
    audio_on_ = line == "AUDIO_ON";
    audio_pending_ = false;
    if (line == "AUDIO_ERROR") {
      status_ = Id::kAudioFailed;
    } else if (status_ == Id::kAudioFailed) {
      status_ = Id::kSharing;
    }
  } else if (line.starts_with("CHAT_READY ")) {
    unread_ = line.substr(11);
  } else if (line == "CHAT_OFF") {
    DisableChat();
  } else if (line == "DISCONNECTED") {
    code_.clear();
    connected_ = false;
    DisableChat();
  } else {
    return false;
  }
  return true;
}

bool HostLauncher::Stop(AfterStop after) {
  if (state_ != State::kRunning) {
    return false;
  }
  state_ = State::kStopping;
  after_stop_ = after;
  DisableChat();
  code_.clear();
  status_ =
      after == AfterStop::kExpired ? Id::kHostCodeExpired : Id::kStoppingHost;
  return true;
}

bool HostLauncher::Finished(Attempt attempt, bool success) {
  if (state_ == State::kIdle || attempt != attempt_) {
    return false;
  }
  diagnostics::End(success);
  const bool expired = stopping() && after_stop_ == AfterStop::kExpired;
  const bool renew = stopping()
                         ? expired || after_stop_ == AfterStop::kRenew
                         : requested_ && success && failure_ == Id::kEmpty;
  if (receipt_.unconfirmed()) {
    status_ = Id::kSaveUnconfirmed;
  } else if (expired) {
    status_ = Id::kHostCodeExpired;
  } else if (stopping() && after_stop_ == AfterStop::kEnd) {
    status_ = Id::kHostEnded;
  } else if (failure_ != Id::kEmpty) {
    status_ = failure_;
  } else {
    status_ = success && !stopping() ? Id::kHostEnded : Id::kHostExited;
  }
  state_ = State::kIdle;
  has_run_ = true;
  requested_ = connected_ = false;
  code_.clear();
  DisableChat();
  return platform_ == Platform::kWindows && renew && !receipt_.unconfirmed();
}

std::string HostLauncher::ChatLabel() const {
  std::string label = l10n::Tr(Id::kChat);
  if (unread_ && !unread_->empty() && *unread_ != "0") {
    label += " (" + *unread_ + ")";
  }
  return label;
}

Id HostLauncher::button_label() const {
  if (state_ != State::kIdle) {
    return Id::kStopAssistance;
  }
  return platform_ == Platform::kMac && !has_run_ ? Id::kGenerateCode
                                                  : Id::kNewCode;
}

}  // namespace remote_desktop
