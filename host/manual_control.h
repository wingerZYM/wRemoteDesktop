#pragma once

#include "base/functional/callback.h"
#include "base/synchronization/lock.h"

namespace remote_desktop {
// One sharing indicator and one client per Host process. The indicator runs
// on the UI thread. Only the session sequence touches the input pipeline.
class ManualControl {
 public:
  ManualControl();
  ~ManualControl();
  static ManualControl& Get();
  void Bind(base::RepeatingCallback<void(bool)> post);
  bool paused();
  void Toggle();

 private:
  base::Lock lock_;
  base::RepeatingCallback<void(bool)> post_;
  bool paused_ = false;
};
}  // namespace remote_desktop
