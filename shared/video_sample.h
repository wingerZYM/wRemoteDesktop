#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace remote_desktop {

struct EncodedTotals {
  uint64_t generation = 0;
  uint64_t bytes = 0;
  uint64_t frames = 0;
  uint64_t keys = 0;
};

// The delay sum and count cover the same outbound RTP packets, including
// retransmissions. Neither measures packets still in the pacer.
struct PacketSendTiming {
  uint64_t packets = 0;
  uint64_t delay_us = 0;
};

struct RtpTotals {
  uint64_t payload = 0;  // WebRTC includes retransmitted payload here.
  uint64_t retransmitted = 0;
  uint32_t nack = 0;
  uint32_t pli = 0;
  std::optional<PacketSendTiming> timing = std::nullopt;
};

struct VideoReading {
  VideoReading();
  ~VideoReading();
  VideoReading(const VideoReading&);
  VideoReading& operator=(const VideoReading&);
  VideoReading(VideoReading&&) noexcept;
  VideoReading& operator=(VideoReading&&) noexcept;
  int64_t time_ms = 0;
  uint64_t route = 0;
  EncodedTotals encoded;
  // IDs stay within the sampler. Never expose them to the launcher or peer.
  std::map<std::string, RtpTotals> streams;
  std::optional<int> rtt_ms;
  std::optional<int> available_bps;
};

struct VideoInterval {
  int64_t duration_ms = 0;
  uint64_t encoded_bytes = 0;
  uint64_t frames = 0;
  uint64_t keys = 0;
  uint64_t primary_bytes = 0;
  uint64_t retry_bytes = 0;
  uint64_t nack = 0;
  uint64_t pli = 0;
  std::optional<PacketSendTiming> timing = std::nullopt;
};

// Measure the entire connection. Rebase instead of mixing incompatible
// intervals, even if growth on another monitor hides a counter reset.
class VideoIntervals {
 public:
  void Reset() { last_.reset(); }

  VideoIntervals();
  ~VideoIntervals();
  std::optional<VideoInterval> Push(const VideoReading& now);

 private:
  std::optional<VideoReading> last_;
};
}  // namespace remote_desktop
