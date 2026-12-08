#pragma once

#include <memory>

#include "base/functional/callback.h"
#include "remoting/client/common/client_status_observer.h"
#include "remoting/protocol/frame_consumer.h"

namespace remoting {
class RemotingClient;
}

namespace remote_desktop {

// The session owns the window. Detach releases its non-owning client reference
// before the remoting connection shuts down.
class ViewerWindow : public remoting::protocol::FrameConsumer,
                     public remoting::ClientStatusObserver {
 public:
  ~ViewerWindow() override = default;
  virtual bool Open(remoting::RemotingClient* client) = 0;
  virtual void Pump() = 0;
  virtual void OnDisplayChanged() = 0;
  virtual void Detach() = 0;
  virtual bool saw_frame() const = 0;
};

std::unique_ptr<ViewerWindow> CreateViewerWindow(base::RepeatingClosure quit,
                                                bool first_frame);

}  // namespace remote_desktop
