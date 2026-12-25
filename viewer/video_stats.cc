#include "remote_desktop/viewer/video_stats.h"

#include <utility>

#include "remoting/protocol/frame_stats.h"

namespace remote_desktop {
namespace {
constexpr char kSharedStream[] = "screen_stream";
}

ViewerVideoStats::ViewerVideoStats() = default;
ViewerVideoStats::~ViewerVideoStats() = default;

void ViewerVideoStats::Open(
    const std::string& label,
    std::unique_ptr<remoting::protocol::MessagePipe> pipe) {
  // The shared channel can arrive before any layout. Also accept the
  // selected stream's exact channel from peers using per-stream labels.
  if (label.empty()) {
    return;
  }
  if (label != kSharedStream) {
    if (!stream_.empty() && label != stream_) {
      return;
    }
    if (channel_ == kSharedStream && dispatcher_ &&
        dispatcher_->is_connected()) {
      return;
    }
  }
  channel_ = label;
  dispatcher_ =
      std::make_unique<remoting::protocol::ClientVideoStatsDispatcher>(label,
                                                                       this);
  dispatcher_->Init(std::move(pipe), this);
}

void ViewerVideoStats::Select(const std::string& label,
                              std::optional<int64_t> screen) {
  stream_ = label;
  screen_ = screen;
  sink_.reset();
}

void ViewerVideoStats::Bind(
    base::WeakPtr<remoting::protocol::VideoStatsStub> sink) {
  sink_ = std::move(sink);
}

bool ViewerVideoStats::is_connected() const {
  return sink_ && dispatcher_ && dispatcher_->is_connected() &&
         !stream_.empty() && (channel_ == kSharedStream || channel_ == stream_);
}

void ViewerVideoStats::OnVideoFrameStats(
    uint32_t frame_id,
    const remoting::protocol::HostFrameStats& stats) {
  if (!is_connected()) {
    return;
  }
  if (stats.screen_id == webrtc::kInvalidScreenId) {
    if (channel_ != stream_) {
      return;
    }
  } else if (stats.screen_id != screen_) {
    return;
  }
  sink_->OnVideoFrameStats(frame_id, stats);
}

void ViewerVideoStats::Close() {
  dispatcher_.reset();
  sink_.reset();
}

}  // namespace remote_desktop
