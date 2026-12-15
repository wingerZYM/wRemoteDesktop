#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace remote_desktop {
inline constexpr char kFeedbackCapability[] = "wrd-video-feedback-v1";
inline constexpr char kQualityCapability[] = "wrd-video-quality-v1";
enum class Quality : uint32_t { kAuto, kSmooth, kDetail, kNative };

// Counters are interval deltas, never cumulative values or screen identifiers.
// stream is an increasing selection epoch scoped to this connection.
struct VideoFeedback {
  VideoFeedback();
  VideoFeedback(const VideoFeedback&);
  VideoFeedback& operator=(const VideoFeedback&);
  uint32_t route = 0;
  uint32_t stream = 0;
  uint32_t sequence = 0;
  uint32_t duration_ms = 0;
  bool visible = false;
  Quality quality = Quality::kAuto;
  uint32_t complete = 0;
  uint32_t submitted = 0;
  uint32_t decoded = 0;
  uint32_t painted = 0;
  uint32_t decode_us = 0;
  uint32_t paint_us = 0;
  uint32_t errors = 0;
  uint32_t no_output = 0;
  uint32_t fallbacks = 0;
  uint32_t pli = 0;
  uint32_t renderer = 0;
  std::string Serialize() const;
  static std::optional<VideoFeedback> Parse(std::string_view wire);
};

// One Host session per child. Only used while evaluating the device path.
// The signaling sequence drains work totals once per network sample.
struct VideoWork {
  std::atomic<bool> source_4k{false};
  std::atomic<uint64_t> captures{0};
  std::atomic<uint64_t> changed_captures{0};
  std::atomic<uint64_t> quiet_tail{0};
  std::atomic<uint64_t> capture_us{0};
  std::atomic<uint64_t> scale_us{0};
  std::atomic<uint64_t> encode_us{0};
  std::atomic<uint64_t> encodes{0};
};
inline constinit VideoWork video_work;
inline constinit std::atomic<bool> measure_video_work{false};
// Host session child. Zero until both peers negotiate adaptive quality.
// Use the target cadence even if WebRTC drops most of the capture inputs.
inline constinit std::atomic<int> adaptive_video_fps{0};

struct HostLoad {
  bool stable = false;
  bool moving = false;
  // Keep the fractional part for the 80% overload threshold at 24 fps.
  double encoded_fps = 0;
  int capture_us = 0;
  int scale_us = 0;
  int encode_us = 0;
};

struct VideoTuning {
  int fps = 30;
  int scale_percent = 100;
  Quality quality = Quality::kAuto;
  bool operator==(const VideoTuning&) const = default;
};

struct DeviceOptions {
  bool fps = false;
  bool resolution = false;
  bool quality = false;
  bool source_4k = false;
};

class DevicePolicy {
 public:
  bool Push(int64_t now,
            uint32_t route,
            const VideoFeedback& feedback,
            HostLoad host,
            DeviceOptions options);
  bool SelectQuality(int64_t now,
                     uint32_t sequence,
                     Quality quality,
                     DeviceOptions options);
  void Interrupt();
  bool Expired(int64_t now) const;
  VideoTuning tuning() const { return tuning_; }
  const char* reason() const { return reason_; }

 private:
  void Step(bool down, DeviceOptions options);
  void SetQuality(Quality quality, DeviceOptions options);
  bool selected_ = false;
  VideoTuning tuning_;
  const char* reason_ = "waiting";
  int64_t last_ = -1;
  uint32_t sequence_ = 0;
  uint32_t stream_ = 0;
  int bad_ms_ = 0;
  int spare_ms_ = 0;
  int stage_ = 0;
};

}  // namespace remote_desktop
