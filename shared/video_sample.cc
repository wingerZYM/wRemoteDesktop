#include "remote_desktop/shared/video_sample.h"

namespace remote_desktop {
VideoReading::VideoReading() = default;
VideoReading::~VideoReading() = default;
VideoReading::VideoReading(const VideoReading&) = default;
VideoReading& VideoReading::operator=(const VideoReading&) = default;
VideoReading::VideoReading(VideoReading&&) noexcept = default;
VideoReading& VideoReading::operator=(VideoReading&&) noexcept = default;
VideoIntervals::VideoIntervals() = default;
VideoIntervals::~VideoIntervals() = default;

std::optional<VideoInterval> VideoIntervals::Push(const VideoReading& now) {
  if (now.streams.empty()) {
    Reset();
    return std::nullopt;
  }
  if (last_ && now.time_ms <= last_->time_ms)
    return std::nullopt;
  const auto old = std::exchange(last_, now);
  if (!old || now.time_ms - old->time_ms > 3000 || now.route != old->route ||
      now.streams.size() != old->streams.size() ||
      now.encoded.generation != old->encoded.generation ||
      now.encoded.bytes < old->encoded.bytes ||
      now.encoded.frames < old->encoded.frames ||
      now.encoded.keys < old->encoded.keys) {
    return std::nullopt;
  }
  VideoInterval result;
  result.duration_ms = now.time_ms - old->time_ms;
  result.encoded_bytes = now.encoded.bytes - old->encoded.bytes;
  result.frames = now.encoded.frames - old->encoded.frames;
  result.keys = now.encoded.keys - old->encoded.keys;
  for (const auto& [id, curr] : now.streams) {
    auto it = old->streams.find(id);
    if (it == old->streams.end())
      return std::nullopt;
    const auto& prev = it->second;
    if (curr.payload < prev.payload ||
        curr.retransmitted < prev.retransmitted || curr.nack < prev.nack ||
        curr.pli < prev.pli)
      return std::nullopt;
    const auto total = curr.payload - prev.payload;
    const auto retry = curr.retransmitted - prev.retransmitted;
    if (retry > total)
      return std::nullopt;
    result.primary_bytes += total - retry;
    result.retry_bytes += retry;
    result.nack += curr.nack - prev.nack;
    result.pli += curr.pli - prev.pli;
  }
  return result;
}
}  // namespace remote_desktop
