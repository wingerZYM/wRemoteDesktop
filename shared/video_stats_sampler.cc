#include "remote_desktop/shared/video_stats_sampler.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "base/functional/bind.h"
#include "base/strings/stringprintf.h"
#include "base/task/bind_post_task.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/ice_selection.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/video_feedback.h"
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

std::optional<PacketSendTiming> PacketTiming(
    const webrtc::RTCOutboundRtpStreamStats& stream) {
  if (!stream.packets_sent || !stream.total_packet_send_delay) {
    return std::nullopt;
  }
  const double seconds = *stream.total_packet_send_delay;
  if (!std::isfinite(seconds) || seconds < 0 || seconds > 1e12) {
    return std::nullopt;
  }
  return PacketSendTiming{*stream.packets_sent,
                          static_cast<uint64_t>(std::round(seconds * 1e6))};
}
}  // namespace

VideoStatsSampler::VideoStatsSampler() = default;
VideoStatsSampler::~VideoStatsSampler() = default;

void VideoStatsSampler::Start(webrtc::PeerConnectionInterface* peer,
                              Callback callback) {
  if (timer_.IsRunning()) {
    return;
  }
  peer_ = peer;
  callback_ = std::move(callback);
  began_ = base::TimeTicks::Now();
  timer_.Start(
      FROM_HERE, base::Seconds(1),
      base::BindRepeating(&VideoStatsSampler::Poll, base::Unretained(this)));
}

void VideoStatsSampler::Stop() {
  CancelCandidateCheck();
  Rebase();
  timer_.Stop();
  callback_.Reset();
  peer_ = nullptr;
}

void VideoStatsSampler::CancelCandidateCheck() {
  candidate_check_.Stop();
  candidate_weak_.InvalidateWeakPtrs();
}

void VideoStatsSampler::Selected(webrtc::PeerConnectionInterface* peer,
                                 std::string_view local,
                                 std::string_view remote) {
  // Count ICE callbacks independently of periodic samples. Two or more
  // distinct pairs may be selected between consecutive video reports.
  CancelCandidateCheck();
  ++selection_;
  if (remote != "prflx") {
    return;
  }
  // One delayed lookup allows trickled candidates to arrive.
  candidate_check_.Start(
      FROM_HERE, base::Milliseconds(1500),
      base::BindOnce(
          &VideoStatsSampler::CheckCandidate, candidate_weak_.GetWeakPtr(),
          webrtc::scoped_refptr<webrtc::PeerConnectionInterface>(peer),
          std::string(local)));
}

void VideoStatsSampler::CheckCandidate(
    webrtc::scoped_refptr<webrtc::PeerConnectionInterface> peer,
    std::string local) {
  auto callback = webrtc::make_ref_counted<StatsCallback>(
      base::BindPostTaskToCurrentDefault(
          base::BindOnce(&VideoStatsSampler::OnCandidate,
                         candidate_weak_.GetWeakPtr(), std::move(local))));
  peer->GetStats(callback.get());
}

void VideoStatsSampler::OnCandidate(std::string local, Report report) {
  if (auto remote = ResolvedRemoteCandidate(*report, selection_, local)) {
    Status(base::StringPrintf("ICE_RESOLVED generation=%u remote=%s",
                              selection_, remote->c_str()));
  }
}

void VideoStatsSampler::Rebase() {
  if (H264Observation::Enabled()) {
    H264Observation::ResetPath();
  }
  if (schedule_) {
    schedule_.Reset();
    H264SendBudget::Get().Reset();
  }
  recheck_.Stop();
  weak_.InvalidateWeakPtrs();
  intervals_.Reset();
  pending_ = {};
  pair_id_.clear();
}

void VideoStatsSampler::Poll() {
  auto now = base::TimeTicks::Now();
  if (!pending_.is_null()) {
    if (now - pending_ < base::Seconds(3)) {
      return;
    }
    VideoReading missing;
    missing.time_ms = (now - began_).InMilliseconds();
    callback_.Run(missing, std::nullopt);
    Rebase();
  }
  last_poll_ = pending_ = now;
  auto callback = webrtc::make_ref_counted<StatsCallback>(
      base::BindPostTaskToCurrentDefault(
          base::BindOnce(&VideoStatsSampler::OnReport, weak_.GetWeakPtr())));
  peer_->GetStats(callback.get());
}

void VideoStatsSampler::ScheduleRecheck(Request request, int64_t skipped_ms) {
  const auto now = base::TimeTicks::Now().since_origin().InMilliseconds();
  if (!H264SendBudget::Get().Pending(request, now)) {
    return;
  }
  const auto next = timer_.desired_run_time().since_origin().InMilliseconds();
  if (auto delay = H264SendBudget::PollDelay(next - skipped_ms)) {
    recheck_.Start(
        FROM_HERE,
        base::Milliseconds(std::max<int64_t>(0, skipped_ms + *delay - now)),
        base::BindOnce(&VideoStatsSampler::PollRecheck, weak_.GetWeakPtr(),
                       request));
  }
}

void VideoStatsSampler::PollRecheck(Request request) {
  const auto now = base::TimeTicks::Now();
  const auto ms = now.since_origin().InMilliseconds();
  // Timer jitter or an outstanding regular poll can make the planned
  // spacing unsafe. Never move the periodic timer for a refinement.
  if (!pending_.is_null() || now - last_poll_ < base::Milliseconds(60) ||
      timer_.desired_run_time() - now < base::Milliseconds(60) ||
      !H264SendBudget::Get().Pending(request, ms)) {
    return;
  }
  ++h264_recheck_polled;
  auto callback = webrtc::make_ref_counted<StatsCallback>(
      base::BindPostTaskToCurrentDefault(base::BindOnce(
          &VideoStatsSampler::OnRecheck, weak_.GetWeakPtr(), request, ms)));
  peer_->GetStats(callback.get());
}

void VideoStatsSampler::OnRecheck(Request request,
                                  int64_t requested_ms,
                                  Report report) {
  H264SendBudget::Get().Update(request, Read(*report, true), requested_ms,
                               report->timestamp().us());
}

VideoReading VideoStatsSampler::Read(const webrtc::RTCStatsReport& report,
                                     bool supplemental) {
  VideoReading reading;
  reading.time_ms = (base::TimeTicks::Now() - began_).InMilliseconds();
  const webrtc::RTCIceCandidatePairStats* selected = nullptr;
  uint32_t changes = 0;
  // Remoting uses max-bundle. Do not attribute an unrelated transport's
  // bandwidth estimate or a previous candidate pair to the video stream.
  for (const auto* stream :
       report.GetStatsOfType<webrtc::RTCOutboundRtpStreamStats>()) {
    if (stream->kind != "video" || !stream->active.value_or(true)) {
      continue;
    }
    const auto* transport =
        stream->transport_id
            ? report.GetAs<webrtc::RTCTransportStats>(*stream->transport_id)
            : nullptr;
    const auto* pair = transport && transport->selected_candidate_pair_id
                           ? report.GetAs<webrtc::RTCIceCandidatePairStats>(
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
                  *stream->nack_count, *stream->pli_count,
                  PacketTiming(*stream)});
  }
  if (selected && !reading.streams.empty()) {
    if (pair_id_ != selected->id() || changes != pair_changes_) {
      if (supplemental) {
        reading.streams.clear();
        return reading;
      }
      pair_id_ = selected->id();
      pair_changes_ = changes;
      ++route_;
    }
    reading.rtt_ms = Metric(selected->current_round_trip_time, 1000);
    reading.available_bps = Metric(selected->available_outgoing_bitrate, 1);
  }
  reading.route = route_;
  reading.encoded = diagnostics::ReadEncodedTotals();
  return reading;
}

void VideoStatsSampler::OnReport(Report report) {
  const auto requested_ms = pending_.since_origin().InMilliseconds();
  pending_ = {};
  auto reading = Read(*report, false);
  auto interval = intervals_.Push(reading);
  H264Observation::Sample shadow;
  if (H264Observation::Enabled()) {
    std::optional<uint32_t> ssrc;
    if (reading.streams.size() == 1) {
      const auto* stream = report->GetAs<webrtc::RTCOutboundRtpStreamStats>(
          reading.streams.begin()->first);
      if (stream) {
        ssrc = stream->ssrc;
      }
    }
    shadow = H264Observation::Report(ssrc, reading.route, reading.encoded,
        base::TimeTicks::Now().since_origin().InMilliseconds());
  }
  if (adaptive_video_fps.load() > 0) {
    if (!schedule_) {
      schedule_ = base::BindPostTaskToCurrentDefault(base::BindRepeating(
          &VideoStatsSampler::ScheduleRecheck, weak_.GetWeakPtr()));
    }
    H264SendBudget::Get().Observe(reading, interval, requested_ms,
                                  report->timestamp().us(), schedule_);
  } else if (schedule_) {
    schedule_.Reset();
    recheck_.Stop();
    H264SendBudget::Get().Reset();
  }
  callback_.Run(reading, interval);
  auto record = diagnostics::RecordVideoInterval(reading, interval, began_, shadow);
  if (!record.empty()) {
    Status(record);
  }
}
}  // namespace remote_desktop
