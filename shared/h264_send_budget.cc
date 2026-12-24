#include "remote_desktop/shared/h264_send_budget.h"

#include <algorithm>
#include <utility>

#include "base/no_destructor.h"

namespace remote_desktop {
namespace {
constexpr int kNoiseBytes = 2048;
constexpr int kMaxAgeMs = 1250;

bool Unchanged(const EncodedTotals& a, const EncodedTotals& b) {
  return a.generation == b.generation && a.frames == b.frames &&
         a.bytes == b.bytes && a.keys == b.keys;
}

bool Clean(const VideoInterval& sample) {
  return !sample.retry_bytes && !sample.nack && !sample.pli &&
         sample.primary_bytes <= 1'000'000'000 &&
         sample.encoded_bytes <= 1'000'000'000;
}

int Rate(const VideoInterval& sample, int64_t duration_ms) {
  return static_cast<int>(
      std::min<uint64_t>(2000, sample.primary_bytes * 8 / duration_ms));
}
}  // namespace

struct H264SendBudget::Retry {
  int64_t skipped_ms;
  int64_t requested_ms;
  int64_t report_us;
  H264RefinementBudget candidate;
  EncodedTotals encoded;
  VideoIntervals progress;
  uint64_t queued;
  int kbps;
};

H264SendBudget::H264SendBudget() = default;
H264SendBudget::~H264SendBudget() = default;

H264SendBudget& H264SendBudget::Get() {
  static base::NoDestructor<H264SendBudget> instance;
  return *instance;
}

void H264SendBudget::Reset() {
  base::AutoLock lock(lock_);
  changes_.clear();
  queued_ = requested_ms_ = report_us_ = kbps_ = 0;
  schedule_.Reset();
  pending_.reset();
  latest_ = {};
}

void H264SendBudget::Observe(const VideoReading& reading,
                             const std::optional<VideoInterval>& interval,
                             int64_t requested_ms,
                             int64_t report_us,
                             Schedule schedule) {
  base::AutoLock lock(lock_);
  const auto epoch = refinement_epoch.load();
  kbps_ = 0;
  const bool continuous = epoch_ == epoch && requested_ms > requested_ms_ &&
                          report_us > report_us_ &&
                          reading.streams.size() == 1 && interval &&
                          interval->duration_ms >= 500 &&
                          interval->duration_ms <= 1500 && Clean(*interval);
  requested_ms_ = requested_ms;
  report_us_ = report_us;
  epoch_ = epoch;
  if (!continuous) {
    changes_.clear();
    queued_ = 0;
    pending_.reset();
    return;
  }
  if (auto retry = pending_.lock()) {
    UpdateLocked(*retry, reading, requested_ms, report_us);
  }
  const int64_t change = static_cast<int64_t>(interval->encoded_bytes) -
                         static_cast<int64_t>(interval->primary_bytes);
  const int64_t carried = queued_ + change;
  changes_.push_back({change, interval->keys != 0, interval->frames == 1});
  if (changes_.size() > 3) {
    changes_.pop_front();
  }
  int64_t start = 0;
  queued_ = 0;
  // A key may flush deltas. With several frames in the same interval
  // their order is unknown. Require both interpretations to agree.
  int64_t flushed = 0;
  for (const auto& delta : changes_) {
    start = queued_;
    queued_ = std::max<int64_t>(0, start + delta.bytes);
    if (delta.key) {
      flushed = delta.single ? std::max<int64_t>(0, delta.bytes) : 0;
    } else {
      flushed = std::max<int64_t>(0, flushed + delta.bytes);
    }
  }
  if (queued_ > kNoiseBytes && !interval->primary_bytes && !interval->frames) {
    changes_.clear();
    queued_ = 0;
    return;
  }
  if (start <= kNoiseBytes || queued_ <= kNoiseBytes ||
      carried - queued_ > kNoiseBytes || !interval->primary_bytes ||
      interval->keys || flushed != queued_) {
    return;
  }
  kbps_ = Rate(*interval, interval->duration_ms);
  latest_ = reading;
  schedule_ = std::move(schedule);
}

std::optional<int> H264SendBudget::PollDelay(int64_t until_regular_ms) {
  // Avoid the 50 ms WebRTC cache on either side of the periodic request.
  if (until_regular_ms >= 420 && until_regular_ms <= 500) {
    return std::nullopt;
  }
  if (until_regular_ms > 500 && until_regular_ms < 580) {
    return static_cast<int>(until_regular_ms - 80);
  }
  return 500;
}

bool H264SendBudget::Pending(const Request& request, int64_t now_ms) {
  base::AutoLock lock(lock_);
  auto retry = request.lock();
  return retry && pending_.lock() == retry &&
         retry->candidate.epoch == refinement_epoch.load() &&
         allow_h264_refinement.load() && now_ms >= retry->skipped_ms &&
         now_ms < retry->skipped_ms + kH264RefineIntervalMs;
}

void H264SendBudget::Update(const Request& request,
                            const VideoReading& reading,
                            int64_t requested_ms,
                            int64_t report_us) {
  base::AutoLock lock(lock_);
  auto retry = request.lock();
  if (retry && pending_.lock() == retry) {
    UpdateLocked(*retry, reading, requested_ms, report_us);
  }
}

void H264SendBudget::UpdateLocked(Retry& retry,
                                  const VideoReading& reading,
                                  int64_t requested_ms,
                                  int64_t report_us) {
  // Keep the original balance even when a burst leaves the rolling
  // history. Only a measured primary payload delta can reduce that debt.
  const int64_t elapsed = requested_ms - retry.requested_ms;
  const auto delta = retry.progress.Push(reading);
  if (retry.candidate.epoch != refinement_epoch.load() ||
      !allow_h264_refinement.load() ||
      !Unchanged(retry.encoded, reading.encoded) || elapsed <= 0 ||
      elapsed > 2000 || report_us <= retry.report_us || !delta ||
      !Clean(*delta) || (!delta->primary_bytes && retry.queued > kNoiseBytes)) {
    pending_.reset();
    return;
  }
  retry.queued -= std::min(retry.queued, delta->primary_bytes);
  if (retry.queued > kNoiseBytes) {
    retry.kbps = std::min(retry.kbps, Rate(*delta, elapsed));
  }
  retry.requested_ms = requested_ms;
  retry.report_us = report_us;
}

std::optional<int> H264SendBudget::SelectQp(
    const H264RefinementBudget& candidate,
    int64_t now_ms,
    int kbps,
    int fullness,
    int still_qp,
    const EncodedTotals& encoded,
    std::shared_ptr<Retry>& retry,
    int* early_kbps) {
  if (early_kbps) {
    *early_kbps = 0;
  }
  if (candidate.early_kbps) {
    kbps = std::min(kbps, candidate.early_kbps);
  }
  if (!allow_h264_refinement.load() ||
      candidate.epoch != refinement_epoch.load()) {
    return std::nullopt;
  }
  Schedule schedule;
  {
    base::AutoLock lock(lock_);
    if (retry) {
      // This is the next actual refresh, after a fresh ComputeQP. A
      // consumed or invalidated request must not fall back to a higher cap.
      if (pending_.lock() != retry) {
        return std::nullopt;
      }
      pending_.reset();
      if (retry->candidate != candidate ||
          !Unchanged(encoded, retry->encoded) ||
          retry->requested_ms <= retry->skipped_ms ||
          now_ms < retry->requested_ms ||
          now_ms - retry->requested_ms > kMaxAgeMs) {
        return std::nullopt;
      }
      auto qp = candidate.SelectQp(now_ms, std::min(kbps, retry->kbps),
                                   fullness, still_qp, retry->queued, true);
      if (qp) {
        ++h264_recheck_allowed;
      }
      return qp;
    }

    const bool measured = kbps_ && schedule_ && epoch_ == candidate.epoch &&
                          now_ms >= requested_ms_ &&
                          now_ms - requested_ms_ <= kMaxAgeMs &&
                          Unchanged(encoded, latest_.encoded);
    if (!candidate.replacement &&
        (!measured || fullness != 0 || still_qp > 46 || still_qp <= 0)) {
      return still_qp;
    }
    const int limit = measured ? std::min(kbps, kbps_) : kbps;
    const uint64_t queued = measured ? queued_ : 0;
    if (fullness != 0) {
      if (early_kbps && !candidate.early_kbps && fullness > 0 &&
          fullness <= 10 &&
          candidate.SelectQp(now_ms, limit, 0, still_qp, queued, true)) {
        *early_kbps = limit;
      }
      return std::nullopt;
    }
    if (auto qp = candidate.SelectQp(now_ms, limit, 0, still_qp, queued)) {
      return qp;
    }
    // Preserve a recoverable full-detail opportunity before settling for
    // a partial delta. Never start a second poll on an early check.
    if (!measured || candidate.early_kbps || still_qp <= 0 || still_qp > 46 ||
        !candidate.SelectQp(now_ms + kH264RefineIntervalMs, limit, 0, 36)) {
      return candidate.SelectQp(now_ms, limit, 0, still_qp, queued, true);
    }
    retry = std::make_shared<Retry>();
    retry->skipped_ms = now_ms;
    retry->requested_ms = requested_ms_;
    retry->report_us = report_us_;
    retry->candidate = candidate;
    retry->encoded = encoded;
    retry->progress.Push(latest_);
    retry->queued = queued_;
    retry->kbps = limit;
    pending_ = retry;
    schedule = schedule_;
  }
  ++h264_recheck_requested;
  schedule.Run(retry, now_ms);
  return std::nullopt;
}

}  // namespace remote_desktop
