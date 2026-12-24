#include "remote_desktop/host/manual_control.h"

#include <utility>

#include "base/no_destructor.h"

namespace remote_desktop {

ManualControl::ManualControl() = default;
ManualControl::~ManualControl() = default;

ManualControl& ManualControl::Get() {
  static base::NoDestructor<ManualControl> control;
  return *control;
}

void ManualControl::Bind(base::RepeatingCallback<void(bool)> post) {
  base::AutoLock guard(lock_);
  post_ = std::move(post);
  paused_ = false;
}

bool ManualControl::paused() {
  base::AutoLock guard(lock_);
  return paused_;
}

void ManualControl::Toggle() {
  base::AutoLock guard(lock_);
  if (post_) {
    paused_ = !paused_;
    post_.Run(paused_);
  }
}

}  // namespace remote_desktop
