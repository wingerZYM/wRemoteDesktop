#ifndef REMOTE_DESKTOP_SHARED_DESKTOP_FIELD_TRIALS_H_
#define REMOTE_DESKTOP_SHARED_DESKTOP_FIELD_TRIALS_H_

#include <string>
#include <string_view>

#include "third_party/webrtc/api/environment/environment.h"
#include "third_party/webrtc/api/field_trials_view.h"

namespace remote_desktop {

// Desktop sources keep a connection alive while producing very little media.
// Limit synthetic bandwidth-estimation traffic in this sending environment.
class DesktopFieldTrials final : public webrtc::FieldTrialsView {
 public:
  explicit DesktopFieldTrials(const webrtc::Environment& environment);
  ~DesktopFieldTrials() override;

  std::string Lookup(std::string_view trial) const override;

 private:
  const webrtc::Environment environment_;
};

}  // namespace remote_desktop

#endif  // REMOTE_DESKTOP_SHARED_DESKTOP_FIELD_TRIALS_H_
