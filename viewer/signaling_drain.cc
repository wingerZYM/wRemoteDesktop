#include "remote_desktop/viewer/signaling_drain.h"

#include <utility>

#include "base/check.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/run_loop.h"
#include "base/timer/timer.h"
#include "remoting/base/http_status.h"

namespace remote_desktop {
namespace {
thread_local SignalingDrain* active_drain = nullptr;
}

SignalingDrain::SignalingDrain() {
  CHECK(!active_drain);
  active_drain = this;
}

SignalingDrain::~SignalingDrain() {
  active_drain = nullptr;
}

SignalingDrain::Response SignalingDrain::Track(Response response) {
  if (!active_drain) {
    return response;
  }
  ++active_drain->pending_;
  return base::BindOnce(
      [](base::ScopedClosureRunner complete, Response callback,
         const remoting::HttpStatus& result) {
        std::move(callback).Run(result);
      },
      base::ScopedClosureRunner(base::BindOnce(
          &SignalingDrain::Complete, active_drain->weak_.GetWeakPtr())),
      std::move(response));
}

void SignalingDrain::Complete() {
  if (--pending_ == 0 && quit_) {
    quit_.Run();
  }
}

void SignalingDrain::Wait() {
  if (!pending_) {
    return;
  }
  base::RunLoop loop;
  quit_ = loop.QuitClosure();
  // An unavailable service must not strand the session process on exit.
  base::OneShotTimer deadline;
  deadline.Start(FROM_HERE, base::Seconds(4), quit_);
  loop.Run();
  quit_.Reset();
}

}  // namespace remote_desktop
