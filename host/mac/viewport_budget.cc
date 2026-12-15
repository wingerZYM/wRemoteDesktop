#include <algorithm>

#include "remote_desktop/host/mac/viewport_connection.h"
#include "remote_desktop/host/mac/viewport_frame.h"
#include "remote_desktop/host/mac/viewport_stream.h"
#include "remote_desktop/shared/host_video.h"
#include "remote_desktop/shared/video_rate.h"
#include "remoting/protocol/webrtc_transport.h"

namespace remoting::protocol {
void MacViewportConnection::StreamBudget(const MacViewportStream* stream,
                                         int cap) {
  if (cap == 0) {
    stream_caps_.erase(stream);
  } else {
    stream_caps_[stream] = cap;
  }
  ApplyViewportBudget();
  // Seed congestion control once, using the transport's effective sender cap
  // (including any relay limit). Leave the minimum unconstrained.
  // TURN/TCP is already seeded at ICE selection, before the first frame.
  const auto* video = remote_desktop::HostVideo::Find(transport_.get());
  if (cap > 0 && !tcp_relay_ && !(video && video->tcp()) &&
      !remote_desktop::TcpDownlink(preferred_min_, preferred_max_) &&
      !seeded_bitrate_ && transport_ && transport_->peer_connection()) {
    auto* peer = transport_->peer_connection();
    for (const auto& sender : peer->GetSenders()) {
      if (sender->media_type() != webrtc::MediaType::VIDEO) {
        continue;
      }
      const auto encodings = sender->GetParameters().encodings;
      if (encodings.empty() || !encodings.front().max_bitrate_bps) {
        continue;
      }
      webrtc::BitrateSettings rates;
      rates.max_bitrate_bps = std::min(cap, *encodings.front().max_bitrate_bps);
      rates.start_bitrate_bps = std::min(*rates.max_bitrate_bps, 4000000);
      seeded_bitrate_ = peer->SetBitrate(rates).ok();
      break;
    }
  }
}

void MacViewportConnection::SetViewport(remote_desktop::VideoViewport size) {
  if (size == viewport_.size || !size.valid()) {
    return;
  }
  viewport_.size = size;
  ++remote_desktop::refinement_epoch;
  if (auto* video = remote_desktop::HostVideo::Find(transport_.get())) {
    video->InterruptDevice();
  }
  // A paused monitor can retain its old cap indefinitely. Use the new
  // viewport immediately, then refine from each stream as captures arrive.
  stream_caps_.clear();
  ApplyViewportBudget();
}

void MacViewportConnection::ApplyDeviceTuning(
    remote_desktop::VideoTuning tuning) {
  if (tuning == tuning_) {
    return;
  }
  ++remote_desktop::refinement_epoch;
  if (tuning.fps != tuning_.fps) {
    for (auto& stream : streams_) {
      if (stream) {
        stream->frame_limit = tuning.fps < 30 ? tuning.fps : 0;
        stream->SetTargetFramerate(frame_rate_);
      }
    }
  }
  tuning_ = tuning;
  stream_caps_.clear();
  ApplyViewportBudget();
}

void MacViewportConnection::SetViewportFrameRate(int fps) {
  if (fps > 0 && frame_rate_ != fps) {
    frame_rate_ = fps;
    stream_caps_.clear();
    ApplyViewportBudget();
  }
}

void MacViewportConnection::SetViewerBitrates(std::optional<int> minimum,
                                              std::optional<int> maximum) {
  preferred_min_ = minimum;
  preferred_max_ = maximum;
  ApplyViewportBudget();
}

void MacViewportConnection::ApplyViewportBudget() {
  auto minimum = preferred_min_;
  auto maximum = preferred_max_;
  const auto* video = remote_desktop::HostVideo::Find(transport_.get());
  const bool tcp = video && video->downlink().generation
                       ? video->tcp()
                       : tcp_relay_ || remote_desktop::TcpDownlink(
                                           preferred_min_, preferred_max_);
  auto requested = remote_desktop::UseViewportOnRoute(tcp)
                       ? viewport_.size
                       : remote_desktop::VideoViewport{};
  if (requested.valid() && video && video->write()) {
    if (tuning_.quality == remote_desktop::Quality::kNative) {
      // Fit() never enlarges a source. Keep reporting the real encoded size.
      requested = {16384, 16384};
    } else {
      requested.width =
          std::max(2, requested.width * tuning_.scale_percent / 100);
      requested.height =
          std::max(2, requested.height * tuning_.scale_percent / 100);
    }
  }
  if (capture_viewport_->data.exchange(requested) != requested) {
    stream_caps_.clear();
  }
  if (requested.valid()) {
    const int fps =
        tuning_.fps < 30 ? std::min(frame_rate_, tuning_.fps) : frame_rate_;
    int cap = video && video->table()
                  ? remote_desktop::PixelBudget(requested.width,
                                                requested.height, fps)
                  : remote_desktop::ViewportBitrateLimit(requested, fps);
    if (!stream_caps_.empty()) {
      cap = 0;
      for (const auto& entry : stream_caps_) {
        cap = std::max(cap, entry.second);
      }
    }
    maximum = maximum && *maximum > 0 ? std::min(*maximum, cap) : cap;
    // The legacy Viewer requests a 10485760 bps minimum.
    // Adaptive sessions let congestion control reach below the viewport cap.
    minimum = 0;
  }
  if (transport_ && transport_->peer_connection()) {
    transport_->SetPreferredBitrates(minimum, maximum);
  }
}
}  // namespace remoting::protocol
