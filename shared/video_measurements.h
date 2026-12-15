#pragma once
#include <atomic>
#include <cstdint>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"

namespace remote_desktop {

// Record only the decoder for the selected inbound track. No packet or
// screen identifiers are included in feedback or diagnostic archives.
class VideoMeasurements {
 public:
  VideoMeasurements();
  struct Totals {
    uint64_t submitted = 0;
    uint64_t errors = 0;
    uint64_t silent = 0;
    uint64_t fallbacks = 0;
    uint64_t paints = 0;
    uint64_t paint_us = 0;
    uint32_t renderer = 0;
  };
  static VideoMeasurements& Get() {
    static base::NoDestructor<VideoMeasurements> stats;
    return *stats;
  }
  Totals Select(uint32_t ssrc) {
    base::AutoLock guard(lock_);
    if (ssrc != selected_) {
      totals_ = {};
      selected_ = ssrc;
    }
    return totals_;
  }
  void Decode(uint32_t ssrc, bool error, bool silent, bool fallback) {
    if (!ssrc || selected_.load() != ssrc) {
      return;
    }
    base::AutoLock guard(lock_);
    if (ssrc != selected_) {
      return;
    }
    ++totals_.submitted;
    totals_.errors += error;
    totals_.silent += silent;
    totals_.fallbacks += fallback;
  }
  void Present(uint64_t elapsed_us, uint32_t renderer) {
    if (!selected_.load()) {
      return;
    }
    base::AutoLock guard(lock_);
    ++totals_.paints;
    totals_.paint_us += elapsed_us;
    totals_.renderer = renderer;
  }

 private:
  base::Lock lock_;
  std::atomic<uint32_t> selected_{0};
  Totals totals_;
};
}  // namespace remote_desktop
