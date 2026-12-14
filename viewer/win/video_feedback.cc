#include "remote_desktop/viewer/win/video_feedback.h"

#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "remote_desktop/shared/video_measurements.h"
#include "third_party/webrtc/api/make_ref_counted.h"
#include "third_party/webrtc/api/peer_connection_interface.h"
#include "third_party/webrtc/api/stats/rtc_stats_collector_callback.h"
#include "third_party/webrtc/api/stats/rtc_stats_report.h"
#include "third_party/webrtc/api/stats/rtcstats_objects.h"

namespace remote_desktop {
namespace {
using Report = webrtc::scoped_refptr<const webrtc::RTCStatsReport>;
class ReceiverCallback : public webrtc::RTCStatsCollectorCallback {
 public:
  explicit ReceiverCallback(base::OnceCallback<void(Report)> done)
      : done_(std::move(done)) {}
  void OnStatsDelivered(const Report& report) override {
    std::move(done_).Run(report);
  }

 private:
  base::OnceCallback<void(Report)> done_;
};
}  // namespace

ViewerFeedback::Totals::Totals() = default;
ViewerFeedback::Totals::Totals(const Totals&) = default;
ViewerFeedback::Totals& ViewerFeedback::Totals::operator=(const Totals&) =
    default;

ViewerFeedback::ViewerFeedback() = default;
ViewerFeedback::~ViewerFeedback() {
  Reset();
}

void ViewerFeedback::Reset() {
  weak_.InvalidateWeakPtrs();
  last_.reset();
  pending_ = {};
  next_ = {};
  track_.clear();
  VideoMeasurements::Get().Select(0);
}

std::optional<std::string> ViewerFeedback::QualityChange(
    const std::string& track,
    uint32_t route,
    bool visible,
    Quality quality) const {
  if (!last_ || !seq_ || !visible || !visible_ || interrupted_ ||
      track != track_ || route != route_ || mode_ == quality) {
    return std::nullopt;
  }
  return std::to_string(route) + "," + std::to_string(stream_) + "," +
         std::to_string(seq_) + "," +
         std::to_string(static_cast<unsigned>(quality));
}

void ViewerFeedback::Poll(webrtc::PeerConnectionInterface* peer,
                          const std::string& track,
                          uint32_t route,
                          bool visible,
                          Quality quality,
                          base::OnceCallback<void(std::string)> send) {
  if (!route || !peer || track.empty()) {
    return;
  }
  const auto now = base::TimeTicks::Now();
  if (route_ != route || track_ != track ||
      (!pending_.is_null() && now - pending_ > base::Seconds(3))) {
    Reset();
    track_ = track;
    route_ = route;
    ++stream_;
  }
  if (!visible) {
    interrupted_ = true;
  }
  // Deliver a menu change on the first admissible interval. Keep normal
  // polls at one second and never issue parallel GetStats requests.
  if (quality != mode_ && last_ && visible) {
    next_ = last_->at + base::Milliseconds(800);
  }
  mode_ = quality;
  visible_ = visible;
  if (now < next_ || !pending_.is_null()) {
    return;
  }
  next_ = now + base::Seconds(1);
  for (const auto& receiver : peer->GetReceivers()) {
    auto media = receiver->track();
    if (!media || media->id() != track) {
      continue;
    }
    pending_ = now;
    auto callback = webrtc::make_ref_counted<ReceiverCallback>(
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            &ViewerFeedback::OnStats, weak_.GetWeakPtr(), std::move(send))));
    peer->GetStats(receiver, callback);
    return;
  }
}

void ViewerFeedback::OnStats(base::OnceCallback<void(std::string)> send,
                             Report report) {
  pending_ = {};
  const auto now = base::TimeTicks::Now();
  next_ = now + base::Seconds(1);
  if (auto feedback = ReadReport(*report, now)) {
    std::move(send).Run(feedback->Serialize());
  }
}

std::optional<VideoFeedback> ViewerFeedback::ReadReport(
    const webrtc::RTCStatsReport& report,
    base::TimeTicks now) {
  const webrtc::RTCInboundRtpStreamStats* video = nullptr;
  for (const auto* in :
       report.GetStatsOfType<webrtc::RTCInboundRtpStreamStats>()) {
    if (in->kind != "video" || !in->frames_received || !in->ssrc) {
      continue;
    }
    if (video) {
      return std::nullopt;
    }
    video = in;
  }
  if (!video || !video->frames_decoded || !video->pli_count ||
      !video->total_decode_time || !std::isfinite(*video->total_decode_time) ||
      *video->total_decode_time < 0 || *video->total_decode_time > 1e9) {
    return std::nullopt;
  }
  const auto data = VideoMeasurements::Get().Select(*video->ssrc);
  Totals t;
  t.ssrc = *video->ssrc;
  t.complete = *video->frames_received;
  t.decoded = *video->frames_decoded;
  t.pli = *video->pli_count;
  t.decode_us = static_cast<uint64_t>(*video->total_decode_time * 1000000);
  t.submitted = data.submitted;
  t.errors = data.errors;
  t.silent = data.silent;
  t.fallbacks = data.fallbacks;
  t.paints = data.paints;
  t.paint_us = data.paint_us;
  t.at = now;
  auto last = std::exchange(last_, t);
  const bool visible = visible_ && !interrupted_;
  interrupted_ = false;
  if (!last || last->ssrc != t.ssrc) {
    if (last) {
      ++stream_;
    }
    return std::nullopt;
  }
  const auto& p = *last;
  const auto elapsed = (now - p.at).InMilliseconds();
  if (elapsed < 800 || elapsed > 2500 || t.complete < p.complete ||
      t.decoded < p.decoded || t.pli < p.pli || t.decode_us < p.decode_us ||
      t.submitted < p.submitted || t.paints < p.paints ||
      t.paint_us < p.paint_us || t.errors < p.errors || t.silent < p.silent ||
      t.fallbacks < p.fallbacks) {
    return std::nullopt;
  }
  VideoFeedback f;
  f.route = route_;
  f.stream = stream_;
  f.sequence = ++seq_;
  f.duration_ms = static_cast<uint32_t>(elapsed);
  f.visible = visible;
  f.quality = mode_;
  f.complete = t.complete - p.complete;
  f.submitted = static_cast<uint32_t>(t.submitted - p.submitted);
  f.decoded = t.decoded - p.decoded;
  f.painted = static_cast<uint32_t>(t.paints - p.paints);
  if (f.decoded) {
    f.decode_us =
        static_cast<uint32_t>((t.decode_us - p.decode_us) / f.decoded);
  }
  if (f.painted) {
    f.paint_us = static_cast<uint32_t>((t.paint_us - p.paint_us) / f.painted);
  }
  f.errors = static_cast<uint32_t>(t.errors - p.errors);
  f.no_output = static_cast<uint32_t>(t.silent - p.silent);
  f.fallbacks = static_cast<uint32_t>(t.fallbacks - p.fallbacks);
  f.pli = t.pli - p.pli;
  f.renderer = data.renderer;
  return f;
}
}  // namespace remote_desktop
