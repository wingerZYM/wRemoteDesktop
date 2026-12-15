#pragma once

#include <atomic>
#include <memory>

#include "base/memory/ref_counted.h"
#include "remote_desktop/shared/video_viewport.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

namespace remote_desktop {

// The connection publishes dimensions, which each capture sequence reads as
// one pair. Streams may finish an in-flight capture after disconnection.
using CaptureViewport = base::RefCountedData<std::atomic<VideoViewport>>;

// A stream's last delivered dimensions also determine whether damage must
// cover the whole new reference picture after a resize.
class ViewportFrames {
 public:
  std::unique_ptr<webrtc::DesktopFrame> Prepare(
      std::unique_ptr<webrtc::DesktopFrame> frame,
      VideoViewport viewport);

 private:
  VideoViewport last_output_;
};

bool ViewportEncodingEnabled();
bool UseViewportOnRoute(bool tcp_relay);
int ViewportBitrateLimit(VideoViewport size, int fps);

}  // namespace remote_desktop
