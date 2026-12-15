#include "remote_desktop/shared/video_stats_sampler.h"

#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/runtime.h"
#include "third_party/webrtc/api/make_ref_counted.h"
#include "third_party/webrtc/api/peer_connection_interface.h"
#include "third_party/webrtc/api/stats/rtc_stats_collector_callback.h"
#include "third_party/webrtc/api/stats/rtc_stats_report.h"
#include "third_party/webrtc/api/stats/rtcstats_objects.h"

namespace remote_desktop {
namespace {
using Report = webrtc::scoped_refptr<const webrtc::RTCStatsReport>;

class StatsCallback : public webrtc::RTCStatsCollectorCallback {
 public:
  explicit StatsCallback(base::OnceCallback<void(Report)> callback)
      : callback_(std::move(callback)) {}
  void OnStatsDelivered(const Report& report) override {
    std::move(callback_).Run(report);
  }

 private:
  base::OnceCallback<void(Report)> callback_;
};

std::optional<int> Metric(std::optional<double> value, double scale) {
  if (!value || !std::isfinite(*value) || *value < 0 ||
      *value * scale > 1000000000) {
    return std::nullopt;
  }
  return static_cast<int>(std::round(*value * scale));
}
}  // namespace

VideoStatsSampler::VideoStatsSampler() = default;
VideoStatsSampler::~VideoStatsSampler() = default;

void VideoStatsSampler::Start(webrtc::PeerConnectionInterface* peer,
                              Callback callback) {
  if (timer_.IsRunning()) {
    return;
  }
  callback_ = std::move(callback);
  began_ = base::TimeTicks::Now();
  timer_.Start(
      FROM_HERE, base::Seconds(1),
      base::BindRepeating(&VideoStatsSampler::Poll, base::Unretained(this),
                          base::Unretained(peer)));
}

void VideoStatsSampler::Stop() {
  timer_.Stop();
  callback_.Reset();
  Rebase();
}

void VideoStatsSampler::Rebase() {
  weak_.InvalidateWeakPtrs();
  intervals_.Reset();
  pending_ = {};
  pair_id_.clear();
}

void VideoStatsSampler::Poll(webrtc::PeerConnectionInterface* peer) {
  auto now = base::TimeTicks::Now();
  if (!pending_.is_null()) {
    if (now - pending_ < base::Seconds(3)) {
      return;
    }
    VideoReading missing;
    missing.time_ms = (now - began_).InMilliseconds();
    callback_.Run(missing, std::nullopt);
    weak_.InvalidateWeakPtrs();
    intervals_.Reset();
  }
  pending_ = now;
  auto callback = webrtc::make_ref_counted<StatsCallback>(
      base::BindPostTaskToCurrentDefault(
          base::BindOnce(&VideoStatsSampler::OnReport, weak_.GetWeakPtr())));
  peer->GetStats(callback.get());
}

void VideoStatsSampler::OnReport(Report report) {
  pending_ = {};
  VideoReading reading;
  reading.time_ms = (base::TimeTicks::Now() - began_).InMilliseconds();
  const webrtc::RTCIceCandidatePairStats* selected = nullptr;
  uint32_t changes = 0;
  // Remoting uses max-bundle. Do not attribute an unrelated transport's
  // bandwidth estimate or a previous candidate pair to the video stream.
  for (const auto* stream :
       report->GetStatsOfType<webrtc::RTCOutboundRtpStreamStats>()) {
    if (stream->kind != "video" || !stream->active.value_or(true)) {
      continue;
    }
    const auto* transport =
        stream->transport_id
            ? report->GetAs<webrtc::RTCTransportStats>(*stream->transport_id)
            : nullptr;
    const auto* pair = transport && transport->selected_candidate_pair_id
                           ? report->GetAs<webrtc::RTCIceCandidatePairStats>(
                                 *transport->selected_candidate_pair_id)
                           : nullptr;
    if (!pair || (selected && selected != pair) || !stream->bytes_sent ||
        !stream->retransmitted_bytes_sent || !stream->nack_count ||
        !stream->pli_count) {
      reading.streams.clear();
      break;
    }
    selected = pair;
    changes = transport->selected_candidate_pair_changes.value_or(0);
    // WebRTC folds RTX substreams into each primary SSRC. Its bytes_sent
    // already includes the payload counted by retransmitted_bytes_sent.
    reading.streams.emplace(
        std::string(stream->id()),
        RtpTotals{*stream->bytes_sent, *stream->retransmitted_bytes_sent,
                  *stream->nack_count, *stream->pli_count});
  }
  if (selected && !reading.streams.empty()) {
    if (pair_id_ != selected->id() || changes != pair_changes_) {
      pair_id_ = selected->id();
      pair_changes_ = changes;
      ++route_;
    }
    reading.rtt_ms = Metric(selected->current_round_trip_time, 1000);
    reading.available_bps = Metric(selected->available_outgoing_bitrate, 1);
  }
  reading.route = route_;
  reading.encoded = diagnostics::ReadEncodedTotals();
  auto interval = intervals_.Push(reading);
  callback_.Run(reading, interval);
  auto record = diagnostics::RecordVideoInterval(reading, interval);
  if (!record.empty()) {
    Status(record);
  }
}
}  // namespace remote_desktop
