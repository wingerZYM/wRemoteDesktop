#pragma once

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"

namespace remoting {
class HttpStatus;
}

namespace remote_desktop {

// The Viewer has one FTL strategy on its session sequence. Track outgoing
// sends until their HTTP callbacks finish or are destroyed on cancellation.
class SignalingDrain {
 public:
  using Response = base::OnceCallback<void(const remoting::HttpStatus&)>;

  SignalingDrain();
  ~SignalingDrain();

  static Response Track(Response response);
  void Wait();

 private:
  void Complete();

  unsigned pending_ = 0;
  base::RepeatingClosure quit_;
  base::WeakPtrFactory<SignalingDrain> weak_{this};
};

}  // namespace remote_desktop
