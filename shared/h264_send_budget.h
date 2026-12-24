#pragma once

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>

#include "base/functional/callback.h"
#include "base/synchronization/lock.h"
#include "remote_desktop/shared/adaptive_video.h"

namespace remote_desktop {

// One Host sender per session process. The signaling sequence owns the
// regular history. The encoder owns the lifetime of a single deferred input.
// No call to WebRTC or to the encoder is made with the lock held.
class H264SendBudget {
 public:
  struct Retry;
  using Request = std::weak_ptr<Retry>;
  using Schedule = base::RepeatingCallback<void(Request, int64_t)>;

  H264SendBudget();
  ~H264SendBudget();
  static H264SendBudget& Get();
  void Reset();
  void Observe(const VideoReading& reading,
               const std::optional<VideoInterval>& interval,
               int64_t requested_ms,
               int64_t report_us,
               Schedule schedule);

  // Supplemental reports never enter the regular intervals or history.
  static std::optional<int> PollDelay(int64_t until_regular_ms);
  bool Pending(const Request& request, int64_t now_ms);
  void Update(const Request& request,
              const VideoReading& reading,
              int64_t requested_ms,
              int64_t report_us);

  // Called after ComputeQP for a real static input. Retain the handle
  // through skips, discard it on a new reference or a successful encode.
  // For a replacement, pass the QP achievable at zero fullness. Nonzero
  // fullness can only return a one-shot ceiling, never a QP to encode.
  std::optional<int> SelectQp(const H264RefinementBudget& candidate,
                              int64_t now_ms,
                              int kbps,
                              int fullness,
                              int still_qp,
                              const EncodedTotals& encoded,
                              std::shared_ptr<Retry>& retry,
                              int* early_kbps = nullptr);

 private:
  void UpdateLocked(Retry& retry,
                    const VideoReading& reading,
                    int64_t requested_ms,
                    int64_t report_us) EXCLUSIVE_LOCKS_REQUIRED(lock_);

  base::Lock lock_;
  struct Change {
    int64_t bytes;
    bool key;
    bool single;
  };
  std::deque<Change> changes_ GUARDED_BY(lock_);
  int64_t queued_ GUARDED_BY(lock_) = 0;
  int64_t requested_ms_ GUARDED_BY(lock_) = 0;
  int64_t report_us_ GUARDED_BY(lock_) = 0;
  uint64_t epoch_ GUARDED_BY(lock_) = 0;
  int kbps_ GUARDED_BY(lock_) = 0;
  VideoReading latest_ GUARDED_BY(lock_);
  Schedule schedule_ GUARDED_BY(lock_);
  Request pending_ GUARDED_BY(lock_);
};

}  // namespace remote_desktop
