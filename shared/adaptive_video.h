#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/shared/video_sample.h"

namespace remote_desktop {

inline constexpr char kRouteCapability[] = "wrd-video-route-v1";
enum class VideoPath { kUnknown, kDirect, kUdp, kTcp, kTls };
VideoPath PathOf(bool relay, std::string_view protocol);
bool StreamRelay(VideoPath path);

// Version is in the authenticated extension type. No ICE identifiers on wire.
struct Downlink {
  uint32_t generation = 0;
  VideoPath path = VideoPath::kUnknown;
  int limit = 0;  // zero only means absent
  std::string Serialize() const;
  static std::optional<Downlink> Parse(std::string_view wire);
};

template <size_t N>
std::optional<std::array<uint32_t, N>> ParseFields(std::string_view wire) {
  if (wire.empty() || wire.size() > N * 11) {
    return std::nullopt;
  }
  std::array<uint32_t, N> values{};
  for (size_t i = 0; i < N; ++i) {
    const size_t end = wire.find(',');
    if ((end == wire.npos) != (i + 1 == N)) {
      return std::nullopt;
    }
    auto part = wire.substr(0, end);
    if (part.empty() || part.size() > 10) {
      return std::nullopt;
    }
    uint64_t number = 0;
    for (char c : part) {
      if (c < '0' || c > '9') {
        return std::nullopt;
      }
      number = 10 * number + (c - '0');
    }
    if (number > UINT32_MAX) {
      return std::nullopt;
    }
    values[i] = static_cast<uint32_t>(number);
    if (end != wire.npos) {
      wire.remove_prefix(end + 1);
    }
  }
  return values;
}

int PixelBudget(int width, int height, int fps);

enum class NetworkState {
  kMissing,
  kIdle,
  kHold,
  kStable,
  kRaise,
  kCongested,
  kSevere,
  kCooldown
};
const char* NetworkReason(NetworkState state);

struct VideoDecision {
  NetworkState state = NetworkState::kMissing;
  int cap = kTcpVideoMaxBps;
  int baseline_ms = 0;
  int excess_ms = 0;
  int retry_permille = 0;
  bool healthy = false;
  bool can_refine = false;
};

// One instance per sending connection. All times are monotonic milliseconds.
class NetworkPolicy {
 public:
  NetworkPolicy();
  void Reset(int hard_limit);
  int Bound(int hard_limit, bool temporary_scale = false);
  bool below_recovery_limit() const { return cap_ < recovery_limit_; }
  int cap() const { return cap_; }
  VideoDecision Tick(int64_t now,
                     std::optional<int> rtt,
                     const std::optional<VideoInterval>& sample,
                     bool encoder_moving,
                     std::optional<int> available_bps = std::nullopt,
                     bool capture_moving = false);

 private:
  int cap_ = kTcpVideoMaxBps;
  int hard_ = kTcpVideoMaxBps;
  // Remember only an actual congestion cut or temporary pixel budget cut.
  int recovery_limit_ = 0;
  int64_t last_ = -1;
  int64_t missing_since_ = -1;
  int64_t reduced_ = -10000;
  int stable_ms_ = 0;
  int congested_ms_ = 0;
  bool cut_while_stalled_ = false;
  bool first_recovery_step_ = false;
  struct RisingWindow {
    int ms = 0;
    int estimate = 0;
    int rises = 0;
    int fast_rises = 0;
    double delivery_margin = 0;
  };
  RisingWindow ramp_;
  struct RecoveryWindow {
    bool slow = true;
    int fast_ms = 0;
    int ms = 0;
    double encoded = 0;
    double primary = 0;
  };
  RecoveryWindow recovery_;
  int previous_retry_ = 0;
  uint64_t previous_pli_ = 0;
  struct Ping {
    int64_t at = -1;
    int ms = 0;
  };
  std::array<Ping, 64> rtt_{};
  size_t cursor_ = 0;
};

// Capture and encoder callbacks are on separate sequences in a Host child.
// Cumulative per Host child. Count frames reaching the wrapper after
// coalescing separately from timer-driven repeats of its previous input.
inline constinit std::atomic<uint64_t> video_input_frames{0};
inline constinit std::atomic<uint64_t> video_motion_frames{0};
inline constinit std::atomic<uint64_t> extrapolated_frames{0};
inline constinit std::atomic<bool> limit_av1_extrapolation{false};
// An epoch invalidates all pending top-offs when conditions change.
inline constinit std::atomic<uint64_t> refinement_epoch{0};
inline constinit std::atomic<bool> allow_refinement{false};
inline constinit std::atomic<bool> allow_h264_refinement{false};
inline constinit std::atomic<uint64_t> refined_frames{0};
inline constinit std::atomic<uint64_t> h264_refine_skipped{0};
inline constinit std::atomic<uint64_t> h264_refine_sent{0};
inline constinit std::atomic<uint64_t> h264_refine_rejected{0};
inline constinit std::atomic<uint64_t> h264_refine_bytes{0};
inline constinit std::atomic<uint64_t> h264_budget_skipped{0};
inline constinit std::atomic<uint64_t> h264_budget_limited{0};
inline constinit std::atomic<uint64_t> h264_recheck_requested{0};
inline constinit std::atomic<uint64_t> h264_recheck_polled{0};
inline constinit std::atomic<uint64_t> h264_recheck_allowed{0};

// A single Host H.264 sender may replace a lost prediction chain at a
// confirmed stop. Never carry a request through a suspended encoder.
inline constexpr int kStopKeyLifetimeMs = 2000;
inline constinit std::atomic<int64_t> stop_key_deadline_ms{0};
// Recover the Host request time from the same exchange that consumes it.
// This clock does not include the delay before the Host detected the stop.
inline std::optional<int64_t> TakeStopKey(int64_t now) {
  const auto deadline = stop_key_deadline_ms.exchange(0);
  if (deadline <= now || deadline < kStopKeyLifetimeMs ||
      now < deadline - kStopKeyLifetimeMs) {
    return std::nullopt;
  }
  return deadline - kStopKeyLifetimeMs;
}

// A sparse delta can spend part of the drained HRD on text. Bound the
// correction by both the available bits per source pixel and a QP floor.
constexpr int StillDeltaQp(int qp, int fullness, int kbps, int64_t pixels) {
  if (fullness != 0 || qp <= 36 || pixels <= 0 ||
      int64_t{kbps} * 16000 < pixels) {
    return qp;
  }
  const int adjustment = int64_t{kbps} * 8000 >= pixels ? 10 : 6;
  return std::max(36, qp - adjustment);
}

struct BudgetResult {
  int limit;
  bool applied;
  bool restored;
};

// Apply must check the peer and every sender, even after a partial failure.
template <typename Apply>
BudgetResult CommitBudget(int previous, int requested, Apply apply) {
  if (apply(requested)) {
    return {requested, true, false};
  }
  const int safe = std::min({previous, requested, kTcpVideoMaxBps});
  return {safe, false, apply(safe)};
}

inline constexpr int kH264RefineWindowMs = 8000;
inline constexpr int kH264RefineIntervalMs = 550;

// Optional deltas after either IDR share the original stop deadline.
// This snapshot belongs to one input. Never carry it through a key retry.
struct H264RefinementBudget {
  int64_t stop_ms;
  uint64_t epoch;
  uint64_t key_bytes;
  int best_qp;
  bool replacement = true;
  // Nonzero only on the single extra input before the next regular slot.
  int early_kbps = 0;
  bool operator==(const H264RefinementBudget&) const = default;

  // A missing QP skips this optional input before it becomes a reference.
  std::optional<int> SelectQp(int64_t now_ms,
                              int kbps,
                              int fullness,
                              int still_qp,
                              uint64_t queued_bytes = 0,
                              bool allow_partial = false) const;
};

// Per H.264 stream. A skipped input never consumes the latest desktop
// update. After motion subsides, sample the current pixels once more even
// if the transport coalesced the final update into an empty rectangle.
class H264Refresh {
 public:
  H264Refresh();
  bool Capture(int64_t now_ms,
               bool changed,
               bool key,
               bool adaptive,
               bool refine = false,
               uint64_t epoch = 0,
               bool stop_key = false);
  // Delivered on the wrapper sequence before Completed(false).
  void RequestEarlyCheck(int kbps);
  bool refining() const { return optional_; }
  bool replacement_input() const { return late_key_; }
  std::optional<H264RefinementBudget> budget() const {
    return optional_ && budget_ && budget_->replacement ? budget_
                                                        : std::nullopt;
  }
  // A normal stop only participates after a QP 51 key and an accepted
  // QP 51 delta. Without a measured backlog it keeps the ordinary QP.
  std::optional<H264RefinementBudget> candidate() const {
    return optional_ && first_delta_ ? budget_ : budget();
  }
  void Completed(bool sent,
                 uint64_t encoded_bytes = 0,
                 int qp = 0,
                 bool key = false);

 private:
  bool pending_ = false;
  bool optional_ = false;
  bool after_stop_key_ = false;
  bool late_key_ = false;
  bool stop_key_ = false;
  bool first_delta_ = false;
  bool partial_sent_ = false;
  bool early_used_ = false;
  int early_kbps_ = 0;
  int64_t early_ms_ = 0;
  std::optional<H264RefinementBudget> budget_;
  int64_t settle_at_ = -1;
  int64_t last_change_ = -1;
  int64_t next_refine_ = -1;
  uint64_t epoch_ = 0;
};

class StillRefiner {
 public:
  bool ShouldSend(int64_t now,
                  bool changed,
                  bool ordinary,
                  bool enabled,
                  uint64_t epoch);

 private:
  int64_t last_change_ = -1;
  int64_t began_ = -1;
  int remaining_ = 0;
  uint64_t epoch_ = 0;
};

}  // namespace remote_desktop
