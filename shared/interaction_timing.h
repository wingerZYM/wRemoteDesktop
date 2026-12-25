#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

#include "base/time/time.h"

namespace remote_desktop::diagnostics {

// Only the class and the timestamp already put on the event channel are kept.
enum class InputKind { kKey, kClick, kWheel, kMove, kCount };

struct ResponseTimes {
  int sent = 0;
  int echoed = 0;
  int matched = 0;
  int64_t total_ms = 0;
  int max_ms = 0;
};

struct InteractionInterval {
  InteractionInterval();
  InteractionInterval(const InteractionInterval&);
  InteractionInterval& operator=(const InteractionInterval&);
  std::array<ResponseTimes, static_cast<size_t>(InputKind::kCount)> inputs{};
  int received = 0;
  int painted = 0;
  int receive_gap_ms = 0;
  int paint_gap_ms = 0;
  int render_max_ms = 0;
  int paint_stalls = 0;
  int paint_wait_ms = 0;
  int key_queue_max_ms = -1;
  int mouse_queue_max_ms = -1;
  int host_capture_wait_max_ms = -1;
  int receive_age_ms = -1;
  int paint_age_ms = -1;
};

// Serialized by the diagnostics store. No wall clock or peer clock is used
// to calculate latency. Data and frame statistics can arrive in either order.
class InteractionTiming {
 public:
  InteractionTiming();
  ~InteractionTiming();
  // Break correlations at ICE reselection, preserving completed observations
  // in the current sampling interval.
  void ResetPath(base::TimeTicks now);
  void QueueDelay(bool keyboard, uint32_t ms);
  void Sent(InputKind kind, base::TimeTicks sent);
  void Received(uint64_t serial, base::TimeTicks now);
  void Painted(uint64_t serial, base::TimeTicks now);
  void Echo(base::TimeTicks sent,
            base::TimeTicks draw_start,
            base::TimeTicks draw_done,
            base::TimeDelta capture_wait,
            base::TimeTicks now);
  InteractionInterval Read(base::TimeTicks now) const;
  void Rotate(base::TimeTicks now);

 private:
  struct Input {
    InputKind kind = InputKind::kCount;
    base::TimeTicks sent;
  };
  struct Frame {
    uint64_t serial;
    base::TimeTicks received;
    base::TimeTicks painted;
    Input input;
    base::TimeDelta capture_wait = base::TimeDelta::Max();
  };
  void Match(Frame& frame);
  std::deque<Input> pending_;
  std::deque<Frame> frames_;
  base::TimeTicks received_;
  base::TimeTicks painted_;
  base::TimeTicks waiting_;
  InteractionInterval interval_;
};

}  // namespace remote_desktop::diagnostics
