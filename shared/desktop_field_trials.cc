#include "remote_desktop/shared/desktop_field_trials.h"

namespace remote_desktop {

DesktopFieldTrials::DesktopFieldTrials(const webrtc::Environment& environment)
    : environment_(environment) {}

DesktopFieldTrials::~DesktopFieldTrials() = default;

std::string DesktopFieldTrials::Lookup(std::string_view trial) const {
  if (trial == "WebRTC-Bwe-LossBasedBweV2") {
    return "PaddingDuration:0ms";
  }
  if (trial == "WebRTC-Bwe-ProbingConfiguration") {
    return "alr_interval:30s";
  }
  return environment_.field_trials().Lookup(trial);
}

}  // namespace remote_desktop
