#include "remote_desktop/app/viewer_status.h"

#include "remote_desktop/app/l10n/language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;

namespace remote_desktop {
bool ViewerStatus::Update(std::string_view event) {
  struct Failure {
    std::string_view event;
    Id text;
  };
  static constexpr Failure failures[] = {
      {"NO_DESKTOP", Id::kNoRemoteDesktop},
      {"PERMISSIONS_REQUIRED", Id::kRemoteNeedsPermission},
      {"CONSENT_DECLINED", Id::kRemoteDeclined},
      {"CONSENT_TIMEOUT", Id::kRemoteTimeout},
      {"CONSENT_ERROR", Id::kRemotePromptError},
      {"CONFIG_ERROR", Id::kMissingConfig},
      {"CODE_UNAVAILABLE", Id::kInvalidCode},
      {"RATE_LIMIT", Id::kRateLimited},
      {"CERT_INVALID", Id::kInvalidCert},
      {"PIN_MISMATCH", Id::kPinMismatch},
      {"UNREACHABLE", Id::kUnreachable},
      {"INVALID", Id::kBadInput},
  };
  if (failed_) {
    return false;
  }
  for (const auto& failure : failures) {
    if (event == failure.event && phase_ < Phase::kConnected) {
      failed_ = true;
      text_ = failure.text;
      return true;
    }
  }
  Phase next;
  loc::Message message;
  if (event == "REQUESTING") {
    next = Phase::kRequesting;
    message = Id::kContactingPeer;
  } else if (event == "CONSENT_REQUIRED") {
    next = Phase::kWaiting;
    message = Id::kAwaitingConsent;
  } else if (event == "CONSENT_ACCEPTED") {
    next = Phase::kAccepted;
    message = Id::kConsentAccepted;
  } else if (event == "CONNECTED") {
    next = Phase::kConnected;
    message = Id::kAwaitingFrame;
  } else if (event.starts_with("FIRST_FRAME ")) {
    next = Phase::kFrame;
    message = {Id::kFirstFrame, std::string(event.substr(12))};
  } else {
    return false;
  }
  if (next <= phase_) {
    return false;
  }
  phase_ = next;
  text_ = std::move(message);
  return true;
}

loc::Message ViewerStatus::FinishMessage(bool success) const {
  if (failed_) {
    return text_;
  }
  if (success || phase_ == Phase::kFrame) {
    return Id::kSessionEnded;
  }
  if (phase_ == Phase::kConnected) {
    return Id::kLostBeforeFrame;
  }
  if (phase_ == Phase::kWaiting) {
    return Id::kLostBeforeConsent;
  }
  return Id::kConnectFailed;
}
}  // namespace remote_desktop
