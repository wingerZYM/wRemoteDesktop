#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace remote_desktop::test {

// Compare elapsed times within one tagged primary frame. The two clocks
// may have different origins. Caller matches the SSRC and RTP sequence
// against actual egress, then serializes feedback and pacing decisions.
class H264PacingFeedback {
 public:
  void Received(int64_t sent_us, int64_t arrived_us) {
    if (last_us_ && sent_us <= *last_us_) {
      return;
    }
    if (!last_us_) {
      first_us_ = sent_us;
      first_arrival_us_ = arrived_us;
    }
    last_us_ = sent_us;
    const int64_t growth =
        (arrived_us - first_arrival_us_) - (sent_us - first_us_);
    if (growth >= 20000) {
      blocked_ = true;
    }
  }

  void Lost() { blocked_ = true; }

  // Use the sender's monotonic clock. A recent report of an old packet
  // cannot authorize a boost. Absence of growth only permits a trial.
  bool CanTry(int64_t now_us) const {
    return !blocked_ && last_us_ && *last_us_ - first_us_ >= 100000 &&
           now_us >= *last_us_ && now_us - *last_us_ <= 150000;
  }

 private:
  std::optional<int64_t> last_us_;
  int64_t first_us_ = 0;
  int64_t first_arrival_us_ = 0;
  bool blocked_ = false;
};

// Test-only decision for one accepted refinement with a dependent frame
// behind it. Keep any shared pacer limit and audio / RTX scheduling intact.
// Use sender-clock milliseconds except for the relative delay growth.
class H264ResumeProbe {
 public:
  enum class State { kWaiting, kBoost, kKeep, kReverted };

  struct Evidence {
    int prior_kbps;       // Confirmed primary throughput of the preceding IDR.
    int64_t remaining;    // Bytes of this refinement only.
    int64_t last_sent;    // Newest positively acknowledged primary packet.
    int64_t span_ms;      // Send span of acknowledgements of this frame.
    int64_t growth_us;    // Max arrival span minus send span, same frame.
    bool lost;
  };

  // Feed once per actual transport feedback report, not once per packet.
  // Freeze both clocks when motion resumes. A growing queue must not extend
  // the deadline or make an old acknowledgement look fresh.
  void Feedback(int64_t now_ms) {
    if (resume_ || (last_ && now_ms <= *last_)) {
      return;
    }
    if (last_) {
      const auto gap = now_ms - *last_;
      if (gap > 250) {
        count_ = 0;
      } else {
        gaps_[count_++ % gaps_.size()] = gap;
      }
    }
    last_ = now_ms;
  }

  void Resume(int64_t now_ms, std::optional<int> rtt_ms) {
    if (resume_) {
      return;
    }
    resume_ = now_ms;
    if (!rtt_ms || *rtt_ms < 0 || *rtt_ms > 500 || !last_ ||
        now_ms < *last_ || count_ < gaps_.size()) {
      state_ = State::kKeep;
      return;
    }
    auto sorted = gaps_;
    std::sort(sorted.begin(), sorted.end());
    period_ms_ = sorted[sorted.size() / 2];
    if (period_ms_ < 10 || now_ms - *last_ > 2 * period_ms_) {
      state_ = State::kKeep;
      return;
    }
    // Budget one packet interval at 385 kbit/s plus a feedback cycle.
    age_ms_ = *rtt_ms + period_ms_ + 25;
    wait_ms_ = std::max<int64_t>(100, age_ms_ + period_ms_);
  }

  // Called before scheduling the next gap for an old video packet.
  // Failure is terminal for this reference, even if later reports improve.
  int Ceiling(int64_t now_ms, const Evidence& e) {
    if (!resume_ || state_ == State::kKeep || state_ == State::kReverted) {
      return 385;
    }
    const int64_t elapsed = now_ms - *resume_;
    if (elapsed >= 0 && elapsed < wait_ms_) {
      return 385;
    }
    const bool unsafe = elapsed < 0 || e.lost || e.growth_us >= 20000 ||
                        e.last_sent > now_ms || now_ms - e.last_sent > age_ms_;
    if (state_ == State::kBoost) {
      if (unsafe) {
        state_ = State::kReverted;
      }
    } else if (unsafe || e.remaining < 16000 || e.prior_kbps < 500 ||
               e.span_ms < 100 || e.last_sent - *resume_ < period_ms_) {
      state_ = State::kKeep;
    } else {
      state_ = State::kBoost;
    }
    return state_ == State::kBoost ? 650 : 385;
  }

  State state() const { return state_; }
  int64_t period_ms() const { return period_ms_; }
  int64_t wait_ms() const { return wait_ms_; }
  int64_t age_ms() const { return age_ms_; }

 private:
  std::array<int64_t, 7> gaps_{};
  size_t count_ = 0;
  std::optional<int64_t> last_;
  std::optional<int64_t> resume_;
  int64_t period_ms_ = 0;
  int64_t wait_ms_ = 0;
  int64_t age_ms_ = 0;
  State state_ = State::kWaiting;
};

// Optional experiment after an age-only withdrawal by H264ResumeProbe.
// One instance per refinement. An explicit loss or delay increase always
// ends the trial. This does not change the original probe's latch.
class H264ResumeRetry {
 public:
  struct Window {
    int64_t payload;     // Confirmed primary bytes, excluding the first.
    int64_t sent_ms;     // Span of the confirmed primary sends.
    int64_t arrival_ms;  // Arrival span of the same primary packets.
    int64_t audio;       // Successful outgoing RTP bytes in the whole phase.
    int64_t retry;       // RTX, never counted as new video.
    int64_t elapsed_ms;  // Wall time of the phase, including feedback delay.
  };

  // A low offered rate alone cannot establish capacity for a faster send.
  // Limit a retry to what the first boost actually delivered, accounting
  // for any growth in concurrent traffic and the current shared limit.
  static int64_t Available(const Window& boost,
                           const Window& recent,
                           int shared_kbps) {
    if (!Valid(recent, 90) || Rate(recent) < 310) {
      return 0;
    }
    return Budget(boost, recent, shared_kbps);
  }

  // The phase-only observer measures primary throughput separately. Keep
  // the same reference ceiling and whole-interval audio/RTX accounting.
  static int64_t Budget(const Window& boost,
                        const Window& recent,
                        int shared_kbps) {
    if (!Valid(boost, 60) || !Valid(recent, 90) || shared_kbps <= 0) {
      return 0;
    }
    const int64_t primary = Rate(boost);
    const int64_t total = std::min<int64_t>(shared_kbps, primary + Busy(boost));
    return std::clamp<int64_t>(total - Busy(recent), 0, primary);
  }

  // The caller offers only acknowledgements of packets sent at or after
  // the withdrawal. Keep watching for loss, delay and a second expiry.
  int Ceiling(int64_t now_ms,
              int64_t withdrawn_ms,
              int64_t period_ms,
              int64_t age_limit_ms,
              const H264ResumeProbe::Evidence& e,
              const Window& boost,
              const Window& recent,
              int shared_kbps) {
    if (done_) {
      return 385;
    }
    if (withdrawn_ms > now_ms || period_ms <= 0 || age_limit_ms <= 0 ||
        e.lost || e.growth_us >= 20000 || e.last_sent > now_ms) {
      done_ = true;
      return 385;
    }
    const bool stale = now_ms - e.last_sent > age_limit_ms;
    if (!started_) {
      // Arm only on the packet that first reverted due to age alone.
      if (now_ms != withdrawn_ms || !stale) {
        done_ = true;
        return 385;
      }
      started_ = true;
    }
    if (!retried_) {
      if (e.remaining < 16000) {
        done_ = true;
        return 385;
      }
      if (e.last_sent - withdrawn_ms < period_ms || recent.sent_ms < 90) {
        return 385;
      }
      // A single review, leaving 20 kbit/s above the partial step.
      if (stale || Available(boost, recent, shared_kbps) < 500) {
        done_ = true;
        return 385;
      }
      retried_ = true;
    } else if (stale) {
      done_ = true;
      return 385;
    }
    return 480;
  }

 private:
  static bool Valid(const Window& w, int min_ms) {
    // Bound inputs to a single short test frame and its concurrent traffic.
    return w.elapsed_ms <= 3000 && w.sent_ms >= min_ms &&
           w.sent_ms <= w.elapsed_ms && w.arrival_ms > 0 && w.payload > 0 &&
           w.payload <= 10000000 && w.audio >= 0 && w.audio <= 10000000 &&
           w.retry >= 0 && w.retry <= 10000000;
  }

  static int64_t Rate(const Window& w) {
    return w.payload * 8 / std::max(w.sent_ms, w.arrival_ms);
  }

  static int64_t Busy(const Window& w) {
    return (8 * (w.audio + w.retry) + w.elapsed_ms - 1) / w.elapsed_ms;
  }

  bool started_ = false;
  bool retried_ = false;
  bool done_ = false;
};

// Test-only alternative to H264ResumeRetry. Start on the age-only withdrawal
// of one refinement. Counters start at that withdrawal and cover a contiguous
// prefix of its acknowledged primary packets. Never include RTX in payload.
class H264WindowRetry {
 public:
  using Window = H264ResumeRetry::Window;
  enum class State { kFirst, kSecond, kBoost, kClosed };
  enum class SpanPolicy {
    kIgnore,
    kNoExpansion,
    kMedianWithReserve,
    kReleaseRecovered,
  };

  explicit H264WindowRetry(SpanPolicy policy = SpanPolicy::kIgnore)
      : span_policy_(policy) {}

  struct Sample {
    Window cumulative;
    int64_t outstanding;  // Sent but unconfirmed primary bytes of this frame.
    int64_t last_rtx_ms;  // Last successful RTX send since withdrawal.
    bool pending_rtx;     // At least one such RTX still lacks a positive ACK.
    // Arrival span minus send span for the whole acknowledged prefix since
    // withdrawal, before either span is rounded down to milliseconds.
    std::optional<int64_t> span_delta_us = std::nullopt;
    std::optional<int64_t> median_delta_us = std::nullopt;
    // Max growth (floored at zero) of the final three packets measured
    // from the first packet of the frame, not from withdrawal.
    std::optional<int64_t> recent_peak_us = std::nullopt;
  };

  // In send order, supply (arrival - first arrival) - (send - first send)
  // for the same contiguous prefix as cumulative. Keep the triples disjoint.
  static std::optional<int64_t> MedianDelta(
      std::span<const int64_t> relative_delays_us) {
    if (relative_delays_us.size() < 6) {
      return std::nullopt;
    }
    auto median = [](std::span<const int64_t, 3> group) {
      std::array<int64_t, 3> values{group[0], group[1], group[2]};
      std::sort(values.begin(), values.end());
      return values[1];
    };
    const auto first = median(relative_delays_us.first<3>());
    const auto last = median(relative_delays_us.last<3>());
    // Both spans belong to a single short refinement.
    if (first < -3000000 || first > 3000000 || last < -3000000 ||
        last > 3000000) {
      return std::nullopt;
    }
    return last - first;
  }

  int Ceiling(int64_t now_ms,
              int64_t period_ms,
              int64_t age_limit_ms,
              const H264ResumeProbe::Evidence& e,
              const Window& boost,
              const Sample& sample,
              int shared_kbps) {
    if (state_ == State::kClosed) {
      return 385;
    }
    const auto& w = sample.cumulative;
    const bool stale = now_ms - e.last_sent > age_limit_ms;
    if (e.lost || e.growth_us >= 20000 || now_ms < e.last_sent ||
        period_ms <= 0 || age_limit_ms <= 0 || sample.outstanding < 0 ||
        w.elapsed_ms < 0 || w.elapsed_ms > 3000 || w.retry < 0 ||
        w.payload < 0 || w.payload > 10000000 || w.arrival_ms < 0 ||
        w.sent_ms < 0 || w.sent_ms > w.elapsed_ms) {
      return Close();
    }
    if (!withdrawn_) {
      if (!stale || w.elapsed_ms != 0) {
        return Close();
      }
      withdrawn_ = now_ms;
    }
    if (now_ms - *withdrawn_ != w.elapsed_ms ||
        (state_ != State::kFirst && stale)) {
      return Close();
    }
    if (state_ == State::kBoost) {
      return w.retry == retry_at_boost_ && !sample.pending_rtx ? 480 : Close();
    }
    if (e.remaining < 16000) {
      return Close();
    }
    if (state_ == State::kFirst) {
      if (w.sent_ms < 60 || e.last_sent - *withdrawn_ < period_ms) {
        return 385;
      }
      if (stale || w.arrival_ms == 0) {
        return Close();
      }
      first_ = sample;
      first_peak_us_ = e.growth_us;
      state_ = State::kSecond;
      return 385;
    }
    const auto& prev = first_.cumulative;
    if (w.sent_ms < prev.sent_ms || w.payload < prev.payload ||
        w.arrival_ms < prev.arrival_ms || w.retry < prev.retry ||
        w.audio < prev.audio) {
      return Close();
    }
    const int64_t sent = w.sent_ms - prev.sent_ms;
    if (sent < 60) {
      return 385;
    }
    // Subtract the prefix so the boundary packet is counted exactly once.
    const int64_t arrival = w.arrival_ms - prev.arrival_ms;
    const int64_t p1 =
        prev.payload * 8 / std::max(prev.sent_ms, prev.arrival_ms);
    const int64_t p2 = (w.payload - prev.payload) * 8 / std::max(sent, arrival);
    const auto growth = sample.outstanding - first_.outstanding;
    // A single packet of jitter is common near a feedback boundary.
    if (arrival == 0 || p1 < 300 || p2 < 347 || p2 * 100 < p1 * 97 ||
        growth > 1200 || (growth > 600 && p2 < p1)) {
      return Close();
    }
    // Compare the same two endpoints once, at the second review. A faster
    // second window alone need not have cleared the first window's delay.
    if (span_policy_ == SpanPolicy::kNoExpansion &&
        (!sample.span_delta_us || *sample.span_delta_us > 0)) {
      return Close();
    }
    if (span_policy_ == SpanPolicy::kMedianWithReserve ||
        span_policy_ == SpanPolicy::kReleaseRecovered) {
      if (!sample.median_delta_us || *sample.median_delta_us > 1000) {
        return Close();
      }
      // Only waive the admission reserve for an old peak after all three
      // recent packets recovered. Keep the full-frame hard stop above.
      const int64_t trend = *sample.median_delta_us;
      const bool recovered = span_policy_ == SpanPolicy::kReleaseRecovered &&
                             e.growth_us == first_peak_us_ && trend <= 0 &&
                             sample.recent_peak_us &&
                             *sample.recent_peak_us >= 0 &&
                             *sample.recent_peak_us <= 15000;
      if (!recovered && e.growth_us > 15000 - std::max<int64_t>(0, trend)) {
        return Close();
      }
    }
    // Only discount an acknowledged burst confined to the first window.
    if (sample.pending_rtx || w.retry != prev.retry ||
        (w.retry &&
         (sample.last_rtx_ms < *withdrawn_ ||
          now_ms - sample.last_rtx_ms < std::max<int64_t>(100, period_ms)))) {
      return Close();
    }
    Window recent = w;
    recent.retry = 0;
    if (H264ResumeRetry::Available(boost, recent, shared_kbps) < 500) {
      return Close();
    }
    retry_at_boost_ = w.retry;
    state_ = State::kBoost;
    return 480;
  }

  State state() const { return state_; }

 private:
  int Close() {
    state_ = State::kClosed;
    return 385;
  }

  std::optional<int64_t> withdrawn_;
  SpanPolicy span_policy_;
  State state_ = State::kFirst;
  Sample first_{};
  int64_t first_peak_us_ = 0;
  int64_t retry_at_boost_ = 0;
};

// Test-only input in egress order. Supply every successful primary packet
// sent at 480 for this frame, including the unconfirmed suffix. Match the
// first positive feedback by SSRC and RTP sequence, never by feedback time.
struct H264BoostWindow {
  struct Ack {
    int64_t sent_us;
    int64_t received_us;  // Receiver clock. Only differences are meaningful.
    int64_t feedback_ms;  // Sender clock, same domain as now_ms.
  };
  struct Packet {
    int64_t bytes;
    std::optional<Ack> ack;
  };

  int64_t sent_us;
  int64_t received_us;
  int64_t kbps;
  int64_t pending;
  int64_t age_margin_ms;

  static std::optional<H264BoostWindow> Measure(
      std::span<const Packet> packets,
      int64_t now_ms,
      int64_t period_ms,
      int64_t age_limit_ms,
      int64_t last_sent_at_expiry_ms) {
    if (packets.size() < 3 || !packets.front().ack || period_ms <= 0 ||
        age_limit_ms <= 0 || now_ms < 0 || last_sent_at_expiry_ms < 0) {
      return std::nullopt;
    }
    const Ack& first = *packets.front().ack;
    const Ack* last = nullptr;
    int64_t pending = 0;
    int64_t payload = 0;
    size_t confirmed = 0;
    for (const auto& packet : packets) {
      if (packet.bytes <= 0 || packet.bytes > 10000000 - pending - payload) {
        return std::nullopt;
      }
      if (!packet.ack) {
        pending += packet.bytes;
        continue;
      }
      const Ack& ack = *packet.ack;
      if (pending || ack.sent_us < 0 || ack.received_us < 0 ||
          ack.sent_us / 1000 > ack.feedback_ms || ack.feedback_ms > now_ms ||
          (last && (ack.sent_us <= last->sent_us ||
                    ack.received_us < last->received_us))) {
        return std::nullopt;
      }
      // The first packet defines both clocks and contributes no bytes.
      if (last) {
        payload += packet.bytes;
      }
      ++confirmed;
      last = &ack;
    }
    if (confirmed < 3 || last->sent_us / 1000 <= last_sent_at_expiry_ms ||
        now_ms - last->feedback_ms >= period_ms) {
      return std::nullopt;
    }
    const int64_t sent = last->sent_us - first.sent_us;
    const int64_t received = last->received_us - first.received_us;
    if (received <= 0 || sent > 3000000 || received > 3000000) {
      return std::nullopt;
    }
    // Project from the batch that confirmed the newest boosted packet.
    // Later audio, duplicates and packets sent at 385 cannot refresh it.
    const int64_t age = now_ms - last->sent_us / 1000;
    const int64_t wait = period_ms - (now_ms - last->feedback_ms);
    if (age > age_limit_ms) {
      return std::nullopt;
    }
    return H264BoostWindow{sent, received,
                           payload * 8000 / std::max(sent, received), pending,
                           age_limit_ms - age - wait};
  }
};

// Observe one old refinement after H264WindowRetry has actually boosted it.
// Call immediately after each Ceiling() on that queue. This observer never
// changes the rate or reopens the closed retry gate.
class H264DequeueReview {
 public:
  using State = H264WindowRetry::State;
  using Sample = H264WindowRetry::Sample;
  using Window = H264WindowRetry::Window;
  enum class Result { kNone, kWaiting, kRejected, kCandidate };
  enum class Measurement { kConfirmedDelta, kBoostOnly };

  explicit H264DequeueReview(
      Measurement measurement = Measurement::kConfirmedDelta)
      : measurement_(measurement) {}

  Result Observe(State state,
                 int64_t now_ms,
                 int64_t period_ms,
                 int64_t age_limit_ms,
                 const H264ResumeProbe::Evidence& e,
                 const Window& boost,
                 const Sample& sample,
                 int shared_kbps,
                 std::span<const H264BoostWindow::Packet> packets = {}) {
    if (done_) {
      return Result::kNone;
    }
    if (!active_) {
      if (state != State::kBoost) {
        done_ = state == State::kClosed;
        return Result::kNone;
      }
      active_ = sample;
    }
    const auto& w = sample.cumulative;
    const auto& start = active_->cumulative;
    const bool invalid = period_ms <= 0 || age_limit_ms <= 0 ||
                         now_ms < e.last_sent || e.lost || e.growth_us < 0 ||
                         e.growth_us >= 20000 || sample.pending_rtx ||
                         w.retry != start.retry || sample.outstanding < 0 ||
                         w.audio < start.audio || w.payload < start.payload ||
                         w.payload > 10000000 || w.sent_ms < start.sent_ms ||
                         w.arrival_ms < start.arrival_ms ||
                         w.elapsed_ms < start.elapsed_ms || w.elapsed_ms > 3000;
    const int64_t age = now_ms - e.last_sent;
    if (!expired_ && state == State::kBoost && !invalid &&
        age <= age_limit_ms) {
      return Result::kNone;
    }
    done_ = true;
    if (invalid || state != State::kClosed || e.remaining < 16000) {
      return Result::kRejected;
    }
    if (!expired_) {
      // One nominal packet interval at 480 kbit/s. The expiry packet
      // already goes out at 385, even for a very short feedback gap.
      if (age <= age_limit_ms || age - age_limit_ms > 20) {
        return Result::kRejected;
      }
      expired_ = Expiry{now_ms, e.last_sent, e.growth_us, e.remaining, sample};
      done_ = false;
      return Result::kWaiting;
    }

    // Consume the very next dequeue, even if no new feedback arrived.
    const auto& prev = expired_->sample;
    const auto& old = prev.cumulative;
    const int64_t gap = now_ms - expired_->time;
    if (gap <= 0 || gap > period_ms || w.elapsed_ms - old.elapsed_ms != gap ||
        age > age_limit_ms || e.last_sent <= expired_->last_sent ||
        e.remaining >= expired_->remaining || w.payload <= old.payload ||
        w.sent_ms <= old.sent_ms || w.arrival_ms < old.arrival_ms ||
        w.audio < old.audio || sample.outstanding >= prev.outstanding ||
        sample.outstanding - active_->outstanding > 1200) {
      return Result::kRejected;
    }
    if (e.growth_us != expired_->peak || !sample.recent_peak_us ||
        *sample.recent_peak_us < 0 || *sample.recent_peak_us > 15000 ||
        *sample.recent_peak_us > e.growth_us || !sample.median_delta_us ||
        *sample.median_delta_us > 1000 ||
        (*sample.median_delta_us > 0 &&
         e.growth_us > 15000 - *sample.median_delta_us)) {
      return Result::kRejected;
    }
    // The only RTX allowed is the settled burst excluded at admission.
    Window recent = w;
    recent.retry = 0;
    if (measurement_ == Measurement::kBoostOnly) {
      const auto phase = H264BoostWindow::Measure(
          packets, now_ms, period_ms, age_limit_ms, expired_->last_sent);
      if (!phase || phase->sent_us < 40000 || phase->kbps < 347 ||
          phase->pending > 1200 || phase->pending > sample.outstanding ||
          sample.outstanding > 2400 || phase->age_margin_ms < 10 ||
          H264ResumeRetry::Budget(boost, recent, shared_kbps) < 500) {
        return Result::kRejected;
      }
    } else {
      const int64_t sent = w.sent_ms - start.sent_ms;
      const int64_t arrival = w.arrival_ms - start.arrival_ms;
      if (sent < 60 || arrival <= 0 ||
          (w.payload - start.payload) * 8 / std::max(sent, arrival) < 347 ||
          H264ResumeRetry::Available(boost, recent, shared_kbps) < 500) {
        return Result::kRejected;
      }
    }
    return Result::kCandidate;
  }

 private:
  struct Expiry {
    int64_t time;
    int64_t last_sent;
    int64_t peak;
    int64_t remaining;
    Sample sample;
  };

  Measurement measurement_;
  std::optional<Sample> active_;
  std::optional<Expiry> expired_;
  bool done_ = false;
};

// Track successful primary egress of one old refinement only. The previous
// packet's ceiling controls the interval ending at this packet. Never
// extrapolate from an unfinished interval or a 385/650 kbit/s interval.
class H264BoostIntervals {
 public:
  static int64_t NominalMs(int64_t bytes) {
    return std::max<int64_t>(20, (bytes * 8 + 479) / 480);
  }

  void Sent(int64_t sent_ms, int64_t payload, bool boosted) {
    if (sent_ms < 0 || sent_ms <= previous_ms_ || payload <= 0 ||
        payload > 6000) {
      *this = H264BoostIntervals();
      return;
    }
    if (previous_interval_) {
      excess_[next_] =
          std::max<int64_t>(0, sent_ms - previous_ms_ - previous_interval_);
      next_ = (next_ + 1) % excess_.size();
      full_ = full_ || next_ == 0;
    }
    previous_ms_ = sent_ms;
    previous_interval_ = boosted ? NominalMs(payload) : 0;
  }

  std::optional<int64_t> JitterMs() const {
    if (!full_) {
      return std::nullopt;
    }
    return *std::max_element(excess_.begin(), excess_.end());
  }

 private:
  std::array<int64_t, 3> excess_{};
  size_t next_ = 0;
  bool full_ = false;
  int64_t previous_ms_ = -1;
  int64_t previous_interval_ = 0;
};

// Stand-alone experiment. Construct only on a kBoostOnly candidate. Call
// once per old-frame primary dequeue, including the qualifying dequeue.
// Discard on a route, stream, reference or frame change. This value limits
// the interval following that packet, not the time it has already waited.
class H264BoostAllowance {
 public:
  enum class Policy {
    kAgeOnly,
    kFeedbackDue,
    kLookAhead,
    kConditional,
    kWaitForFeedback
  };
  enum class Stop {
    kNone,
    kInvalid,
    kRisk,
    kBudget,
    kAge,
    kDue,
    kReserve,
    kOutstanding,
    kPeak
  };

  H264BoostAllowance(Policy policy, int64_t period_ms, int64_t age_limit_ms)
      : policy_(policy),
        period_(period_ms),
        age_limit_(age_limit_ms),
        waiting_(policy == Policy::kWaitForFeedback) {}

  // feedback_ms is the first batch confirming e.last_sent, not the latest
  // transport callback. Audio, duplicates and RTX cannot extend the window.
  int Ceiling(int64_t now_ms,
              int64_t feedback_ms,
              int64_t payload,
              const H264ResumeProbe::Evidence& e,
              const H264ResumeRetry::Window& boost,
              const H264WindowRetry::Sample& sample,
              int shared_kbps,
              std::optional<int64_t> jitter_ms = std::nullopt) {
    if (stop_ != Stop::kNone) {
      return 385;
    }
    const auto& w = sample.cumulative;
    if (period_ <= 0 || age_limit_ < period_ || age_limit_ > 3000 ||
        e.last_sent < 0 || feedback_ms < e.last_sent || now_ms < feedback_ms ||
        now_ms <= last_.checked || e.last_sent < last_.sent ||
        feedback_ms < last_.batch ||
        (last_.sent >= 0 &&
         (e.last_sent == last_.sent) != (feedback_ms == last_.batch)) ||
        payload <= 0 || payload > 6000 || payload > e.remaining ||
        sample.outstanding < 0 || e.growth_us < 0 || w.retry < 0) {
      return Close(Stop::kInvalid);
    }
    if (e.lost || e.growth_us >= 20000 || sample.pending_rtx ||
        (last_.sent >= 0 && w.retry != last_.retry)) {
      return Close(Stop::kRisk);
    }
    const bool advanced = e.last_sent > last_.sent;
    if (last_.sent >= 0 && advanced) {
      // Detect a late batch even when it arrived between two dequeues.
      if (feedback_ms - last_.sent > age_limit_) {
        return Close(Stop::kAge);
      }
      if (policy_ != Policy::kAgeOnly && feedback_ms - last_.batch > period_) {
        return Close(Stop::kDue);
      }
    }
    const int64_t until_due = period_ - (now_ms - feedback_ms);
    if (policy_ != Policy::kAgeOnly && until_due <= 0) {
      return Close(Stop::kDue);
    }
    auto recent = w;
    recent.retry = 0;  // Only the previously settled burst was waived.
    if (sample.outstanding > 6000 - payload ||
        H264ResumeRetry::Budget(boost, recent, shared_kbps) < 500) {
      return Close(Stop::kBudget);
    }

    // A typical full packet occupies about 20 ms at 480 kbit/s. Never
    // reclaim a spent slot merely because a callback or packet was early.
    const int64_t interval = H264BoostIntervals::NominalMs(payload);
    const int64_t age_left = age_limit_ - (now_ms - e.last_sent);
    const bool conditional = policy_ == Policy::kConditional ||
                             policy_ == Policy::kWaitForFeedback;
    if (conditional) {
      if (!jitter_ms || *jitter_ms < 0 || *jitter_ms > 3000) {
        return Close(Stop::kInvalid);
      }
      if (last_.sent < 0) {
        entry_outstanding_ = sample.outstanding;
      }
    }
    if (waiting_) {
      // Keep draining at 385. No slot is spent and no timer is started.
      // A later dequeue can use a batch received on time between dequeues.
      if (age_left < 0) {
        return Close(Stop::kAge);
      }
      if (last_.sent < 0 || !advanced) {
        last_ = {now_ms, e.last_sent, feedback_ms, w.retry};
        return 385;
      }
      if (feedback_ms <= last_.checked) {
        return Close(Stop::kInvalid);
      }
      waiting_ = false;
    }
    if (age_left < interval || (!advanced && credits_ == 0)) {
      return Close(Stop::kAge);
    }
    if (policy_ == Policy::kLookAhead && until_due < interval) {
      return Close(Stop::kDue);
    }
    if (conditional) {
      if (advanced) {
        used_ = false;
      }
      if (used_) {
        return Close(Stop::kDue);
      }
      // Within half a packet of the projected deadline, permit at most
      // one more accelerated interval before new primary feedback.
      if (until_due <= interval + std::max<int64_t>(10, *jitter_ms)) {
        if (age_left < interval + *jitter_ms + 10) {
          return Close(Stop::kReserve);
        }
        // Keep the original baseline across refreshes. A partially
        // drained burst must not silently acquire a new backlog allowance.
        if (sample.outstanding + payload - entry_outstanding_ > 3600) {
          return Close(Stop::kOutstanding);
        }
        // Scheduling uncertainty and projected overshoot consume the
        // delay reserve. Neither is an observed network delay.
        const int64_t reserve_ms =
            *jitter_ms + std::max<int64_t>(0, interval - until_due);
        if (e.growth_us + reserve_ms * 1000 >= 20000) {
          return Close(Stop::kPeak);
        }
        used_ = true;
      }
    }
    const int64_t slots = age_left / interval;
    credits_ = (advanced ? slots : std::min(credits_, slots)) - 1;
    last_ = {now_ms, e.last_sent, feedback_ms, w.retry};
    return 480;
  }

  int64_t credits() const { return credits_; }
  Stop stop() const { return stop_; }

 private:
  int Close(Stop why) {
    credits_ = 0;
    stop_ = why;
    return 385;
  }

  Policy policy_;
  int64_t period_;
  int64_t age_limit_;
  struct Checkpoint {
    int64_t checked;
    int64_t sent;
    int64_t batch;
    int64_t retry;
  };
  Checkpoint last_{-1, -1, -1, 0};
  int64_t credits_ = 0;
  bool waiting_;
  int64_t entry_outstanding_ = 0;
  bool used_ = false;
  Stop stop_ = Stop::kNone;
};

// Experiment for a single already identified, otherwise idle video queue.
// Call OnVideo only on the first packet of a new frame. A dependent delta
// must stay behind the refinement. A key may replace it via WebRTC's own
// keyframe flushing. No encoder bitrate or transport-wide setting changes.
class H264PacingProbe {
 public:
  H264PacingProbe(uint32_t ssrc, uint32_t timestamp, int64_t start_ms)
      : ssrc_(ssrc), timestamp_(timestamp), start_ms_(start_ms) {}

  void OnVideo(uint32_t ssrc, uint32_t timestamp, bool key) {
    if (ssrc != ssrc_ || key) {
      active_ = false;
    } else if (timestamp != timestamp_) {
      resumed_ = true;
    }
  }

  // A shared queue cannot safely assign a video rate to other traffic.
  void OnOtherTraffic() { active_ = false; }

  void OnMarker(uint32_t ssrc, uint32_t timestamp) {
    if (ssrc == ssrc_ && timestamp == timestamp_) {
      active_ = false;
    }
  }

  // pacing_kbps is the unadjusted WebRTC pacing rate, not goodput.
  // Wait for congestion feedback and latch a downgrade for this frame.
  // Never use long-queue acceleration as evidence of spare capacity.
  // Omit feedback to reproduce the original pacing-rate-only control.
  std::optional<int> Ceiling(int64_t now_ms,
                             int pacing_kbps,
                             const H264PacingFeedback* feedback = nullptr) {
    const int64_t elapsed = now_ms - start_ms_;
    if (elapsed < 0 || elapsed >= 3000) {
      active_ = false;
    }
    if (!active_) {
      return std::nullopt;
    }
    constexpr int kResumeKbps = 650;
    if (pacing_kbps < 2 * kResumeKbps) {
      headroom_ = false;
    }
    if (!resumed_ || !headroom_ || elapsed < 350 ||
        (feedback && !feedback->CanTry(now_ms * 1000))) {
      return 385;
    }
    return kResumeKbps;
  }

 private:
  const uint32_t ssrc_;
  const uint32_t timestamp_;
  const int64_t start_ms_;
  bool active_ = true;
  bool resumed_ = false;
  bool headroom_ = true;
};

}  // namespace remote_desktop::test
