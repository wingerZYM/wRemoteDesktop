#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

#include "base/functional/function_ref.h"
#include "remote_desktop/shared/video_sample.h"

namespace remote_desktop {

// Read-only comparison for a single Host. No encoder or pacer calls. The
// wrapper owns one instance, including the previous stop's first delta.
class H264Observation {
 public:
  struct Progress {
    uint64_t key_bytes;
    uint64_t reported_queue;
    uint64_t input_queue;
    int64_t age_ms;
    bool candidate = false;
  };
  struct Estimate {
    uint64_t key_bytes;
    uint64_t qp46_bytes;
    bool history;
    uint64_t actual_bytes = 0;
    int actual_qp = 0;
  };
  struct Sample {
    std::optional<Progress> progress;
    std::optional<Estimate> estimate;
  };

  static bool Enabled() { return enabled_.load(std::memory_order_relaxed); }
  static void Enable(bool enabled);
  static void ResetPath();
  // Only successful outgoing media video packets. No RTP identifiers,
  // payload, or pixel features leave the process.
  static void Primary(uint32_t ssrc,
                      uint32_t timestamp,
                      bool first,
                      uint64_t bytes);
  // Periodic signaling callback. Return the most recent observation of
  // each kind and snapshot the primary counter for the next interval.
  static Sample Report(std::optional<uint32_t> ssrc,
                       uint64_t route,
                       const EncodedTotals& encoded,
                       int64_t now_ms);

  using Pixel = base::FunctionRef<uint8_t(int, int)>;
  void Input(int64_t now_ms,
             bool changed,
             bool key,
             bool stop,
             bool replacement,
             int width,
             int height,
             Pixel pixel,
             bool candidate = false);
  void Completed(bool accepted,
                 bool key,
                 int qp,
                 uint64_t bytes,
                 uint32_t timestamp,
                 const EncodedTotals& encoded);

 private:
  struct Layout {
    int width = 0;
    int height = 0;
    int busy = 0;
    int x4 = 0;
    int y8 = 0;
    uint64_t bytes = 0;
    bool Matches(const Layout& other) const;
  };
  struct History {
    Layout layout;
    uint64_t first_bytes;
  };
  static Layout Measure(int width, int height, Pixel pixel);
  inline static constinit std::atomic<bool> enabled_{false};
  uint64_t path_ = 0;
  uint64_t generation_ = 0;
  std::optional<History> previous_;
  std::optional<History> current_;
  std::optional<Layout> pending_;
  std::optional<Estimate> estimate_;
  std::optional<uint32_t> timestamp_;
  uint64_t key_bytes_ = 0;
  uint64_t frame_ = 0;
};

}  // namespace remote_desktop
