#include "remote_desktop/shared/h264_observation.h"

#include <algorithm>
#include <utility>

#include "base/no_destructor.h"
#include "base/synchronization/lock.h"

namespace remote_desktop {
namespace {
constexpr uint64_t kMaxFrame = 64 * 1024 * 1024;

struct Frame {
  uint32_t timestamp;
  uint64_t bytes;
};

struct Interval {
  Frame primary;
  uint64_t frame;
  int64_t time_ms;
};

struct Path {
  std::optional<uint32_t> ssrc;
  uint64_t route = 0;
  uint64_t generation = 0;
  std::optional<Frame> latest;
  std::optional<Interval> reported;
  H264Observation::Sample sample;
};

struct Ledger {
  base::Lock lock;
  Path path GUARDED_BY(lock);
  uint64_t epoch GUARDED_BY(lock) = 1;
};

Ledger& Get() {
  static base::NoDestructor<Ledger> ledger;
  return *ledger;
}

bool Close(uint64_t current, uint64_t previous, int percent) {
  const auto diff = std::max(current, previous) - std::min(current, previous);
  return previous && diff * 100 <= previous * percent;
}
}  // namespace

void H264Observation::Enable(bool enabled) {
  enabled_.store(false);
  ResetPath();
  enabled_.store(enabled);
}

void H264Observation::ResetPath() {
  auto& ledger = Get();
  base::AutoLock lock(ledger.lock);
  ledger.path = {};
  ++ledger.epoch;
}

void H264Observation::Primary(uint32_t ssrc,
                              uint32_t timestamp,
                              bool first,
                              uint64_t bytes) {
  auto& ledger = Get();
  base::AutoLock lock(ledger.lock);
  auto& path = ledger.path;
  if (path.ssrc != ssrc) {
    return;
  }
  if (first) {
    path.latest = Frame{timestamp, 0};
  }
  if (!path.latest || path.latest->timestamp != timestamp ||
      bytes > kMaxFrame - path.latest->bytes) {
    path.latest.reset();
    return;
  }
  path.latest->bytes += bytes;
}

H264Observation::Sample H264Observation::Report(std::optional<uint32_t> ssrc,
                                                uint64_t route,
                                                const EncodedTotals& encoded,
                                                int64_t now_ms) {
  auto& ledger = Get();
  base::AutoLock lock(ledger.lock);
  auto& path = ledger.path;
  if (!ssrc || path.ssrc != ssrc || path.route != route ||
      path.generation != encoded.generation) {
    ++ledger.epoch;
    path = {};
    path.ssrc = ssrc;
    path.route = route;
    path.generation = encoded.generation;
    return {};
  }
  path.reported.reset();
  if (path.latest) {
    path.reported = Interval{*path.latest, encoded.frames, now_ms};
  }
  return std::exchange(path.sample, {});
}

bool H264Observation::Layout::Matches(const Layout& other) const {
  return width == other.width && height == other.height &&
         Close(bytes, other.bytes, 2) && Close(busy, other.busy, 3) &&
         Close(x4, other.x4, 10) && Close(y8, other.y8, 10);
}

// Match the sparse 16x16 sampling grid of the two-stop hardware replay.
// Called only on a requested static replacement, outside the packet lock.
H264Observation::Layout H264Observation::Measure(int width,
                                                 int height,
                                                 Pixel pixel) {
  Layout result{width, height};
  for (int y = 0; y <= height - 16; y += 16) {
    for (int x = 16 * ((y / 16 * 7 + 3) % 13); x <= width - 16; x += 16 * 13) {
      for (int i = y; i < y + 16; i += 4) {
        for (int j = x; j < x + 16; j += 4) {
          int dark = 0;
          for (int row = i; row < i + 4; ++row) {
            for (int col = j; col < j + 4; ++col) {
              const bool value = pixel(col, row) < 128;
              dark += value;
              if (col && col == j) {
                result.x4 += value != (pixel(col - 1, row) < 128);
              }
              if (row && row % 8 == 0) {
                result.y8 += value != (pixel(col, row - 1) < 128);
              }
            }
          }
          result.busy += dark && dark != 16;
        }
      }
    }
  }
  return result;
}

void H264Observation::Input(int64_t now_ms,
                            bool changed,
                            bool key,
                            bool stop,
                            bool replacement,
                            int width,
                            int height,
                            Pixel pixel,
                            bool candidate) {
  auto& ledger = Get();
  {
    base::AutoLock lock(ledger.lock);
    auto& path = ledger.path;
    if (path_ != ledger.epoch) {
      *this = {};
      path_ = ledger.epoch;
      generation_ = path.generation;
    }
    if (!path.ssrc) {
      return;
    }
    auto& old = path.reported;
    auto& fresh = path.latest;
    // A skipped refinement can be followed by several idle captures before
    // the next report. Keep the real candidate's pre-encode measurement.
    const auto& saved = path.sample.progress;
    if ((candidate || !saved || !saved->candidate) && !changed && !key &&
        timestamp_ && old && fresh && old->frame == frame_ &&
        *timestamp_ == old->primary.timestamp &&
        *timestamp_ == fresh->timestamp && old->primary.bytes <= fresh->bytes &&
        fresh->bytes <= key_bytes_ + 2048 && now_ms >= old->time_ms &&
        now_ms - old->time_ms <= 1250) {
      path.sample.progress = Progress{
          key_bytes_, key_bytes_ - std::min(key_bytes_, old->primary.bytes),
          key_bytes_ - std::min(key_bytes_, fresh->bytes),
          now_ms - old->time_ms, candidate};
    }
  }
  pending_.reset();
  if (stop) {
    previous_ = std::exchange(current_, std::nullopt);
  }
  if (key || changed || stop) {
    timestamp_.reset();
    estimate_.reset();
  }
  if (key && replacement && !changed && width > 0 && height > 0 &&
      width <= 16384 && height <= 16384) {
    pending_ = Measure(width, height, pixel);
  }
}

void H264Observation::Completed(bool accepted,
                                bool key,
                                int qp,
                                uint64_t bytes,
                                uint32_t timestamp,
                                const EncodedTotals& encoded) {
  auto& ledger = Get();
  base::AutoLock lock(ledger.lock);
  if (path_ != ledger.epoch || !ledger.path.ssrc ||
      generation_ != encoded.generation || !accepted || !bytes ||
      bytes > kMaxFrame) {
    *this = {};
    return;
  }
  auto& sample = ledger.path.sample;
  if (key) {
    timestamp_ = timestamp;
    frame_ = encoded.frames;
    key_bytes_ = bytes;
    estimate_.reset();
    if (pending_) {
      current_.reset();
    }
    if (pending_ && qp == 51) {
      pending_->bytes = bytes;
      const bool matched = previous_ && previous_->first_bytes &&
                           pending_->Matches(previous_->layout);
      uint64_t predicted = (bytes * 125 + 99) / 100;
      if (matched) {
        const uint64_t last = previous_->layout.bytes;
        const uint64_t numerator =
            bytes * (100 * previous_->first_bytes + 3 * last);
        predicted = (numerator + 100 * last - 1) / (100 * last);
      }
      current_ = History{*pending_, 0};
      estimate_ = Estimate{bytes, predicted, matched};
      sample.estimate = estimate_;
    }
  } else {
    if (estimate_ && current_ && encoded.frames == frame_ + 1) {
      estimate_->actual_bytes = bytes;
      estimate_->actual_qp = qp;
      sample.estimate = estimate_;
      if (qp == 46) {
        current_->first_bytes = bytes;
      }
    }
    timestamp_.reset();
    estimate_.reset();
  }
  pending_.reset();
}
}  // namespace remote_desktop
