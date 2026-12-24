#include "remote_desktop/shared/adaptive_video.h"

#include <algorithm>
#include <array>
#include <utility>

namespace remote_desktop {

VideoPath PathOf(bool relay, std::string_view protocol) {
  if (protocol.empty()) {
    return VideoPath::kUnknown;
  }
  if (!relay) {
    return VideoPath::kDirect;
  }
  if (protocol == "tls" || protocol == "ssltcp") {
    return VideoPath::kTls;
  }
  if (protocol == "tcp") {
    return VideoPath::kTcp;
  }
  return protocol == "udp" ? VideoPath::kUdp : VideoPath::kUnknown;
}

bool StreamRelay(VideoPath path) {
  return path == VideoPath::kTcp || path == VideoPath::kTls;
}

std::string Downlink::Serialize() const {
  return std::to_string(generation) + "," +
         std::to_string(static_cast<int>(path)) + "," + std::to_string(limit);
}

std::optional<Downlink> Downlink::Parse(std::string_view wire) {
  const auto fields = ParseFields<3>(wire);
  if (!fields) {
    return std::nullopt;
  }
  auto [generation, path, limit] = *fields;
  if (!generation || path > static_cast<unsigned>(VideoPath::kTls) ||
      limit > kMaxVideoBps || (limit && limit < 1000)) {
    return std::nullopt;
  }
  return Downlink{generation, static_cast<VideoPath>(path),
                  static_cast<int>(limit)};
}

int PixelBudget(int width, int height, int fps) {
  constexpr std::array<int, 5> pixels{0, 1280 * 720, 1920 * 1080, 2560 * 1440,
                                      3840 * 2160};
  constexpr std::array<int, 5> bps{0, 4000000, 8000000, 12000000, 20000000};
  const int64_t area =
      std::clamp<int64_t>(int64_t{width} * height, 0, pixels.back());
  size_t i = 1;
  while (area > pixels[i]) {
    ++i;
  }
  auto rate = bps[i - 1] + (area - pixels[i - 1]) * (bps[i] - bps[i - 1]) /
                               (pixels[i] - pixels[i - 1]);
  return std::clamp<int64_t>(rate * std::clamp(fps, 1, 120) / 30, 1000,
                             kMaxVideoBps);
}

const char* NetworkReason(NetworkState state) {
  switch (state) {
    case NetworkState::kMissing:
      return "missing";
    case NetworkState::kIdle:
      return "idle";
    case NetworkState::kHold:
      return "hold";
    case NetworkState::kStable:
      return "stable";
    case NetworkState::kRaise:
      return "raise";
    case NetworkState::kCongested:
      return "congested";
    case NetworkState::kSevere:
      return "severe";
    case NetworkState::kCooldown:
      return "cooldown";
  }
  return "missing";
}

NetworkPolicy::NetworkPolicy() = default;

void NetworkPolicy::Reset(int limit) {
  *this = NetworkPolicy();
  Bound(limit);
}

int NetworkPolicy::Bound(int limit, bool temporary_scale) {
  if (temporary_scale || limit != hard_) {
    ramp_ = {};
    first_recovery_step_ = false;
  }
  if (limit != hard_) {
    recovery_ = {};
    stable_ms_ = 0;
  }
  hard_ = std::clamp(limit, 1, kMaxVideoBps);
  // A temporary reduction of the capture size also reduces its pixel
  // budget. Preserve the goal, but always enforce the current hard limit.
  if (!temporary_scale) {
    recovery_limit_ = std::min(recovery_limit_, hard_);
  } else if (hard_ < cap_) {
    recovery_limit_ =
        std::max(recovery_limit_, std::min(cap_, kTcpVideoMaxBps));
  }
  return cap_ = std::min(cap_, hard_);
}

VideoDecision NetworkPolicy::Tick(int64_t now,
                                  std::optional<int> rtt,
                                  const std::optional<VideoInterval>& sample,
                                  bool encoder_moving,
                                  std::optional<int> available_bps,
                                  bool capture_moving) {
  // Keep the window only if this sample qualifies too. All early exits,
  // including a route rebase, a missing interval or a cut, break the run.
  auto window = std::exchange(recovery_, RecoveryWindow{});
  const auto previous_ramp = std::exchange(ramp_, RisingWindow{});
  VideoDecision result;
  auto finish = [&](NetworkState state) {
    result.state = state;
    result.cap = cap_;
    return result;
  };
  if (now <= last_) {
    return finish(NetworkState::kMissing);
  }
  const auto previous = last_;
  last_ = now;
  if (previous >= 0 && now - previous > 2000) {
    stable_ms_ = congested_ms_ = previous_retry_ = 0;
    previous_pli_ = 0;
  }
  if (previous >= 0 && now - previous > 3000) {
    cap_ = std::min(cap_, kTcpVideoMaxBps);
  }
  if (!rtt || !sample || sample->duration_ms < 500 ||
      sample->duration_ms > 2000 ||
      (!sample->primary_bytes && !sample->retry_bytes)) {
    if (missing_since_ < 0) {
      missing_since_ = previous >= 0 ? previous : now;
    }
    if (now - missing_since_ >= 3000) {
      cap_ = std::min(cap_, kTcpVideoMaxBps);
    }
    stable_ms_ = congested_ms_ = previous_retry_ = 0;
    previous_pli_ = 0;
    return finish(NetworkState::kMissing);
  }
  missing_since_ = -1;
  rtt_[cursor_++ % rtt_.size()] = {now, *rtt};
  std::array<int, 64> sorted{};
  size_t n = 0;
  for (auto ping : rtt_) {
    if (ping.at >= 0 && now - ping.at <= 60000) {
      sorted[n++] = ping.ms;
    }
  }
  std::sort(sorted.begin(), sorted.begin() + n);
  result.baseline_ms = sorted[(n - 1) / 10];
  result.excess_ms = std::max(0, *rtt - result.baseline_ms);
  const auto& s = *sample;
  double total = static_cast<double>(s.primary_bytes) + s.retry_bytes;
  double retry = s.retry_bytes / total;
  result.retry_permille = static_cast<int>(retry * 1000);
  const bool producing = encoder_moving && s.frames > s.keys;
  const bool pli_burst = producing && !s.keys && s.pli + previous_pli_ >= 2 &&
                         retry * 1000 > previous_retry_;
  previous_pli_ = producing && !s.keys ? s.pli : 0;
  previous_retry_ = result.retry_permille;
  const bool good = result.excess_ms < 20 && retry < .01 && !s.pli;
  const bool severe = (retry >= .10 && result.excess_ms >= 100) || pli_burst;
  const bool congested = retry >= .03 && result.excess_ms >= 50;
  const auto since = now - reduced_;
  result.healthy = good && since >= 10000;
  // A static delta consumes the existing allocation. It does not raise
  // the cap. Allow it after the queue clears even during the raise cooldown.
  result.can_refine =
      result.healthy || (since >= 3000 && result.excess_ms < 40 &&
                         !s.retry_bytes && !s.pli && s.primary_bytes);
  if (!producing && !capture_moving) {
    stable_ms_ = congested_ms_ = 0;
    return finish(NetworkState::kIdle);
  }
  // The pacer can starve the encoder while the desktop keeps changing.
  // Capture alone may support one cut on substantial retransmission and
  // RTT evidence. It cannot establish capacity or healthy device load.
  const int dt = static_cast<int>(s.duration_ms);
  const bool delivering =
      std::min(s.encoded_bytes, s.primary_bytes) * 8000.0 >= .70 * cap_ * dt;
  // A few deltas can slip through while the pacer is still draining RTX.
  // Re-arm only after a clean delivery or substantial new video throughput.
  const bool resumed =
      producing && !s.keys && s.primary_bytes && (good || delivering);
  if (resumed) {
    cut_while_stalled_ = false;
  }
  if (!producing || cut_while_stalled_) {
    result.healthy = false;
    stable_ms_ = 0;
    if (cut_while_stalled_ || s.keys || s.retry_bytes < 4096) {
      congested_ms_ = 0;
      previous_pli_ = 0;
      return finish(NetworkState::kHold);
    }
  }
  congested_ms_ = congested ? congested_ms_ + dt : 0;
  if (since >= 2000 && (severe || congested_ms_ >= 2000)) {
    recovery_limit_ =
        std::max(recovery_limit_, std::min(cap_, kTcpVideoMaxBps));
    cap_ = std::max(std::min(500000, cap_),
                    static_cast<int>(int64_t{cap_} * (severe ? 60 : 75) / 100));
    reduced_ = now;
    first_recovery_step_ = cap_ >= 2000000;
    cut_while_stalled_ = capture_moving && !resumed;
    stable_ms_ = congested_ms_ = 0;
    return finish(severe ? NetworkState::kSevere : NetworkState::kCongested);
  }
  // RTP overhead and WebRTC's encoder adjustment can leave primary video
  // at 75-80% even with the selected pair pinned at the reduced limit.
  // Recover only the previous budget, with evidence of both production
  // and delivery. A burst draining the pacer alone must not trigger a raise.
  const bool recovering = below_recovery_limit();
  const bool at_limit =
      recovering && available_bps && *available_bps >= .95 * cap_;
  const bool demand =
      (at_limit && delivering) || s.primary_bytes * 8000.0 >= .85 * cap_ * dt;
  const bool clean = producing && good && !s.keys && since - dt >= 10000;
  bool window_demand = false;
  bool saturated = false;
  // After a cut GCC can climb slowly below the sender cap. Allow one
  // step of headroom on a sustained ramp, never on a flat estimate or
  // a draining queue. Subsequent steps still need demand at the new cap.
  if (first_recovery_step_ && recovering && clean && capture_moving &&
      available_bps && *available_bps >= .60 * cap_ && !s.retry_bytes &&
      result.excess_ms < 10 && s.frames * 1000.0 >= 15 * dt &&
      std::min(s.primary_bytes, s.encoded_bytes) * 8000.0 >=
          .65 * *available_bps * dt) {
    if (now - previous <= 2000 && previous_ramp.estimate &&
        *available_bps >= 1.01 * previous_ramp.estimate) {
      ramp_.ms = previous_ramp.ms;
      ramp_.rises = previous_ramp.rises + 1;
      ramp_.delivery_margin = previous_ramp.delivery_margin;
      if (*available_bps >= 1.04 * previous_ramp.estimate) {
        ramp_.fast_rises = previous_ramp.fast_rises + 1;
      }
    }
    ramp_.estimate = *available_bps;
    ramp_.ms += dt;
    // A frame may straddle the stats boundary. Require 65% individually
    // and 70% over the ramp, integrating against each interval's own BWE.
    ramp_.delivery_margin += std::min(s.primary_bytes, s.encoded_bytes) -
                             .70 * *available_bps * dt / 8000.0;
    // A short run of small increases can still be the near-capacity
    // sawtooth. Wait five seconds, unless the last two gains were large.
    // Count the crossing sample even if it jumps straight past 95%.
    window_demand =
        *available_bps >= .80 * cap_ && ramp_.delivery_margin >= 0 &&
        ramp_.rises >= 2 &&
        (ramp_.ms >= 5000 || (ramp_.ms >= 3000 && ramp_.fast_rises >= 2));
  }
  // After repeated cuts a low-rate encoder may deliver only 2-5 fps.
  // Without capture feedback, adjacent intervals can split a large frame
  // and its packets. Require sustained encoder motion, a pinned estimate
  // and clean delivery. Never use the relaxed 45% threshold in that case.
  const bool sparse_encoder = reduced_ >= 0 && cap_ < 2000000 &&
                              available_bps && *available_bps >= .98 * cap_ &&
                              s.frames >= 2 && s.frames * 1000.0 <= 5 * dt &&
                              !s.retry_bytes && result.excess_ms < 10;
  if (!window_demand && clean && at_limit &&
      (capture_moving || sparse_encoder) && s.encoded_bytes &&
      s.primary_bytes) {
    if (now - previous > 2000) {
      window = {};
    }
    window.slow &= capture_moving && s.frames * 1000.0 <= 5 * dt;
    window.ms += dt;
    window.encoded += s.encoded_bytes;
    window.primary += s.primary_bytes;
    // At normal frame rates, two clean intervals individually showing
    // demand suffice to restore a previous cap. Never accelerate probing
    // above that cap, sparse output, or a queue draining after a stall.
    const bool fast =
        delivering && !s.retry_bytes && s.frames * 1000.0 >= 15 * dt;
    // Carry at most one second of clean delivery across a rise only if
    // the next sample also saturates the new limit at normal frame rate.
    saturated = fast && cap_ >= 2000000 && result.excess_ms < 10 &&
                *available_bps >= .98 * cap_ && s.frames * 1000.0 >= 20 * dt;
    if (window.ms == dt && !saturated) {
      window.fast_ms = 0;
    }
    window.fast_ms = fast ? window.fast_ms + dt : 0;
    if (window.fast_ms >= 2000 && window.fast_ms > dt) {
      window_demand = true;
    } else if (window.ms < 5000) {
      recovery_ = window;
    } else {
      const double fraction = window.slow ? .45 : .70;
      window_demand = std::min(window.encoded, window.primary) * 8000.0 >=
                      fraction * cap_ * window.ms;
    }
  }
  if (!clean || (!demand && !window_demand)) {
    stable_ms_ = 0;
    return finish(since < 10000 ? NetworkState::kCooldown
                                : NetworkState::kHold);
  }
  stable_ms_ += dt;
  if ((window_demand || stable_ms_ >= 5000) && cap_ < hard_) {
    recovery_ = {};
    if (saturated && window_demand) {
      recovery_.fast_ms = std::min(1000, dt);
    }
    first_recovery_step_ = false;
    ramp_ = {};
    const int goal = recovering ? std::min(recovery_limit_, hard_) : hard_;
    cap_ = std::min<int64_t>(goal, int64_t{cap_} * 115 / 100);
    stable_ms_ = 0;
    return finish(NetworkState::kRaise);
  }
  return finish(NetworkState::kStable);
}

std::optional<int> H264RefinementBudget::SelectQp(int64_t now_ms,
                                                  int kbps,
                                                  int fullness,
                                                  int still_qp,
                                                  uint64_t queued_bytes,
                                                  bool allow_partial) const {
  // The 10-second Viewer sample uses a different clock. Leave half a
  // second for encoding and delivery, without extending the 8 s input
  // window. The smoothed encoder allocation is only a payload estimate.
  constexpr int kSendByMs = 9500;
  if (stop_ms < 0 || now_ms < stop_ms ||
      now_ms - stop_ms > kH264RefineWindowMs || kbps <= 0 || fullness != 0 ||
      !key_bytes || still_qp <= 0) {
    return std::nullopt;
  }
  const int64_t left_ms = kSendByMs - (now_ms - stop_ms);
  // Include outstanding primary payload in the time occupied by this
  // choice. A partial text improvement warrants a shorter wait on motion.
  const auto available = [&](int max_ms) {
    const uint64_t capacity =
        std::min<int64_t>(left_ms, max_ms) * std::min(kbps, 2000) / 8;
    return capacity - std::min(capacity, queued_bytes);
  };
  const auto bytes = available(3000);
  // Approximate delta / latest IDR size ratios on the Intel Mac text
  // probe, in percent. Compare by division to avoid scaling key_bytes.
  // Never request more detail than StillDeltaQp or repeat a worse QP.
  constexpr struct {
    int floor;
    unsigned percent;
  } levels[] = {{36, 350}, {41, 250}, {42, 225}, {43, 200},
                {44, 150}, {45, 135}, {46, 125}};
  for (const auto& level : levels) {
    const int qp = std::max(still_qp, level.floor);
    if (qp < best_qp && qp <= 46 && key_bytes <= bytes * 100 / level.percent) {
      return qp;
    }
  }
  // Only the first delta against a replacement QP 51 IDR has been
  // measured at these levels. QP 49 and 50 lost text detail vs the IDR.
  if (allow_partial && replacement && best_qp == 51) {
    const auto partial = available(1200);
    if (still_qp <= 47 && key_bytes <= partial * 100 / 55) {
      return 47;
    }
    if (still_qp <= 48 && key_bytes <= partial * 100 / 35) {
      return 48;
    }
  }
  return std::nullopt;
}

H264Refresh::H264Refresh() = default;

void H264Refresh::RequestEarlyCheck(int kbps) {
  if (kbps > 0 && optional_ && budget_ && budget_->replacement &&
      !early_used_) {
    early_kbps_ = kbps;
    early_used_ = true;
  }
}

bool H264Refresh::Capture(int64_t now,
                          bool changed,
                          bool key,
                          bool adaptive,
                          bool refine,
                          uint64_t epoch,
                          bool stop_key) {
  optional_ = false;
  const int early = std::exchange(early_kbps_, 0);
  if (budget_) {
    budget_->early_kbps = 0;
  }
  stop_key_ = adaptive && stop_key;
  if (epoch != epoch_ || !adaptive || changed || stop_key || key) {
    budget_.reset();
    first_delta_ = false;
    partial_sent_ = false;
    early_used_ = false;
  }
  if (epoch != epoch_) {
    next_refine_ = -1;
    epoch_ = epoch;
  }
  if (!adaptive) {
    last_change_ = settle_at_ = next_refine_ = -1;
  } else if (changed || stop_key) {
    after_stop_key_ = stop_key;
    last_change_ = now;
    // The first frame of a new stream may be the last changed frame.
    // Its external rate controller is known only after the first output.
    next_refine_ = now + 500;
    settle_at_ = stop_key ? -1 : now + 200;
  } else if (settle_at_ >= 0 && now >= settle_at_) {
    pending_ = true;
    settle_at_ = -1;
  }
  // A later key request replaces the prediction reference, not the
  // stop time. Only arm after WebRTC accepts the replacement.
  late_key_ = key && !stop_key && !changed && after_stop_key_ &&
              next_refine_ >= 0 && now > last_change_ &&
              now - last_change_ <= kH264RefineWindowMs;
  if (pending_ || changed || key) {
    return true;
  }
  // Only the external H.264 controller accounts for the cost of each
  // extra delta. Do not retry an optional skip as a lost desktop update.
  const auto quiet_ms = now - last_change_;
  if (!refine || partial_sent_ || next_refine_ < 0 || quiet_ms < 0 ||
      quiet_ms > kH264RefineWindowMs) {
    return false;
  }
  if (now < next_refine_) {
    // A missed early check never displaces the next regular attempt.
    if (!early || !budget_ || now <= next_refine_ - kH264RefineIntervalMs) {
      return false;
    }
    budget_->early_kbps = early;
    early_ms_ = now;
    optional_ = true;
    return true;
  }
  // Under a severe allocation cut, the first few attempts can all be
  // skipped while the full-size IDR drains. Space the final attempts out.
  // The stop IDR can take several seconds to drain before a first
  // refinement is allowed. Leave time for more than one delta afterwards,
  // bounded to 14 regular attempts plus one early check per replacement.
  const int interval = after_stop_key_   ? kH264RefineIntervalMs
                       : quiet_ms < 2000 ? 300
                       : quiet_ms < 4500 ? 500
                                         : 1000;
  next_refine_ = now + interval;
  optional_ = true;
  return true;
}

void H264Refresh::Completed(bool sent,
                            uint64_t encoded_bytes,
                            int qp,
                            bool key) {
  pending_ = !sent && !optional_;
  if (sent || encoded_bytes || key) {
    early_kbps_ = 0;
  }
  if (key) {
    budget_.reset();
  }
  if ((late_key_ || (stop_key_ && qp == 51)) && key && sent && encoded_bytes &&
      qp > 0) {
    budget_ = H264RefinementBudget{last_change_, epoch_, encoded_bytes, qp,
                                   late_key_};
  }
  if (!optional_) {
    return;
  }
  // A successful callback only means WebRTC accepted the frame. Compare
  // these bytes with primary RTP and Viewer feedback on separate clocks.
  if (sent) {
    if (budget_ && !budget_->replacement) {
      if (first_delta_ || qp != 51 || !encoded_bytes) {
        budget_.reset();
      }
      first_delta_ = true;
    }
    if (budget_ && qp > 0) {
      // A partial delta spends the rest of this reference's allowance.
      // A fresh allocation alone cannot justify appending a larger delta.
      partial_sent_ = budget_->replacement && (qp == 47 || qp == 48);
      budget_->best_qp = std::min(budget_->best_qp, qp);
    }
    if (budget_ && budget_->early_kbps) {
      next_refine_ = early_ms_ + kH264RefineIntervalMs;
    }
    ++h264_refine_sent;
    h264_refine_bytes += encoded_bytes;
  } else if (encoded_bytes) {
    ++h264_refine_rejected;
  } else {
    ++h264_refine_skipped;
  }
}

bool StillRefiner::ShouldSend(int64_t now,
                              bool changed,
                              bool ordinary,
                              bool enabled,
                              uint64_t epoch) {
  if (epoch != epoch_ || !ordinary || !enabled) {
    remaining_ = 0;
    began_ = last_change_ = -1;
    epoch_ = epoch;
  }
  if (!enabled || !ordinary) {
    return false;
  }
  if (changed) {
    if (last_change_ < 0 || now - last_change_ > 200) {
      began_ = now;
    }
    last_change_ = now;
    remaining_ = now - began_ >= 200 ? 2 : 0;
    return false;
  }
  if (remaining_ && now - last_change_ >= (remaining_ == 2 ? 300 : 500) &&
      now - last_change_ <= 1000) {
    --remaining_;
    return true;
  }
  return false;
}
}  // namespace remote_desktop
