#pragma once

#include <gdk/gdk.h>

#include <cstdint>
#include <optional>
#include <set>

#include "remote_desktop/viewer/viewport.h"
#include "remoting/proto/event.pb.h"

namespace remoting::protocol {
class InputStub;
}

namespace remote_desktop {

// Tracks only presses forwarded to the current remote session.
class GtkViewerInput {
 public:
  GtkViewerInput();
  ~GtkViewerInput();
  GtkViewerInput(const GtkViewerInput&) = delete;
  GtkViewerInput& operator=(const GtkViewerInput&) = delete;

  bool Handle(const GdkEvent& event, remoting::protocol::InputStub* input,
              std::optional<int64_t> screen, VideoRect video, int backing_scale = 1);
  void Release(remoting::protocol::InputStub* input);

 private:
  bool HandleKey(const GdkEventKey& key, remoting::protocol::InputStub& input);
  void ReleaseButtons(remoting::protocol::InputStub* input);

  std::set<uint32_t> keys_;
  std::set<remoting::protocol::MouseEvent::MouseButton> buttons_;
};

}  // namespace remote_desktop
