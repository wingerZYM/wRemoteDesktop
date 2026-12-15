#include "remote_desktop/shared/desktop_field_trials.h"

#include <utility>

namespace remote_desktop {

DesktopFieldTrials::DesktopFieldTrials(
    const webrtc::Environment& environment,
    std::shared_ptr<const std::atomic_bool> stream_only)
    : environment_(environment), stream_only_(std::move(stream_only)) {}

DesktopFieldTrials::~DesktopFieldTrials() = default;

std::string DesktopFieldTrials::Lookup(std::string_view trial) const {
  // Use the same loss-recovery padding as Chromium 138 only if the
  // forced TURN configuration is known before GCC reads its parameters.
  // Keep infrequent idle probes and the former default on every other path.
  if (trial == "WebRTC-Bwe-LossBasedBweV2" &&
      !(stream_only_ && stream_only_->load())) {
    return "PaddingDuration:0ms";
  }
  if (trial == "WebRTC-Bwe-ProbingConfiguration") {
    return "alr_interval:30s";
  }
  return environment_.field_trials().Lookup(trial);
}

}  // namespace remote_desktop
