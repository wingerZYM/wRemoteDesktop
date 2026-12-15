#include "remote_desktop/shared/video_feedback.h"

#include <algorithm>
#include <array>

#include "remote_desktop/shared/adaptive_video.h"

namespace remote_desktop {

VideoFeedback::VideoFeedback() = default;
VideoFeedback::VideoFeedback(const VideoFeedback&) = default;
VideoFeedback& VideoFeedback::operator=(const VideoFeedback&) = default;

std::string VideoFeedback::Serialize() const {
  std::string result;
  for (uint32_t field :
       {route, stream, sequence, duration_ms, uint32_t(visible),
        uint32_t(quality), complete, submitted, decoded, painted, decode_us,
        paint_us, errors, no_output, fallbacks, pli, renderer}) {
    if (!result.empty()) {
      result += ',';
    }
    result += std::to_string(field);
  }
  return result;
}

std::optional<VideoFeedback> VideoFeedback::Parse(std::string_view wire) {
  const auto fields = ParseFields<17>(wire);
  if (!fields) {
    return std::nullopt;
  }
  auto [route, stream, seq, ms, visible, mode, complete, submitted, decoded,
        painted, decode_us, paint_us, errors, silent, fallbacks, pli,
        renderer] = *fields;
  if (!route || !stream || !seq || ms < 750 || ms > 2500 || visible > 1 ||
      mode > 3 || renderer > 3 || decode_us > 2500000 || paint_us > 2500000 ||
      std::max({complete, submitted, decoded, painted, errors, silent,
                fallbacks, pli}) > 600) {
    return std::nullopt;
  }
  VideoFeedback f;
  f.route = route;
  f.stream = stream;
  f.sequence = seq;
  f.duration_ms = ms;
  f.visible = visible != 0;
  f.quality = static_cast<Quality>(mode);
  f.complete = complete;
  f.submitted = submitted;
  f.decoded = decoded;
  f.painted = painted;
  f.decode_us = decode_us;
  f.paint_us = paint_us;
  f.errors = errors;
  f.fallbacks = fallbacks;
  f.pli = pli;
  f.renderer = renderer;
  f.no_output = silent;
  return f;
}

void DevicePolicy::Interrupt() {
  stage_ = bad_ms_ = spare_ms_ = 0;
  reason_ = "waiting";
}

bool DevicePolicy::Expired(int64_t now) const {
  return last_ < 0 || now - last_ > 3000;
}

void DevicePolicy::Step(bool down, DeviceOptions options) {
  const bool smooth = tuning_.quality == Quality::kSmooth;
  const bool native = tuning_.quality == Quality::kNative;
  auto fps = [&] {
    auto& f = tuning_.fps;
    if (!options.fps || (down ? f == 15 : f == 30)) {
      return false;
    }
    f = down ? (f == 30 ? 24 : 15) : (f == 15 ? 24 : 30);
    return true;
  };
  auto size = [&] {
    auto& s = tuning_.scale_percent;
    // Detail mode keeps at least 3/4 of the fitted width and height.
    const int floor = tuning_.quality == Quality::kDetail ? 75 : 50;
    if (native || !options.resolution || (down ? s <= floor : s == 100)) {
      return false;
    }
    s += down ? -25 : 25;
    return true;
  };
  // Undo the last adjustment first, always changing a single variable.
  if (smooth == down) {
    if (!size()) {
      fps();
    }
  } else if (!fps()) {
    size();
  }
}

void DevicePolicy::SetQuality(Quality quality, DeviceOptions options) {
  // Start at the sustainable middle cadence only for a measured 4K
  // source. A fast device can still restore 30 fps through the spare path.
  const bool native_4k =
      options.fps && options.source_4k && quality == Quality::kNative;
  tuning_ = {native_4k ? 24 : 30, 100, quality};
  Interrupt();
  reason_ = "mode";
}

bool DevicePolicy::SelectQuality(int64_t now,
                                 uint32_t sequence,
                                 Quality quality,
                                 DeviceOptions options) {
  // One immediate selection per accepted report. Do not synthesize a
  // measurement, advance the sequence or postpone expiry.
  if (!options.quality || Expired(now) || sequence != sequence_ || selected_ ||
      quality == tuning_.quality) {
    return false;
  }
  selected_ = true;
  SetQuality(quality, options);
  return true;
}

bool DevicePolicy::Push(int64_t now,
                        uint32_t route,
                        const VideoFeedback& f,
                        HostLoad host,
                        DeviceOptions options) {
  if (f.route != route || f.stream < stream_ || f.sequence <= sequence_ ||
      (!options.quality && f.quality != Quality::kAuto) ||
      (last_ >= 0 && now - last_ < 750)) {
    return false;
  }
  const bool reset =
      Expired(now) || f.stream != stream_ || f.sequence != sequence_ + 1;
  const int ms = static_cast<int>(f.duration_ms);
  const bool gap = last_ >= 0 && (now - last_ > 1800 || ms > 1800);
  last_ = now;
  sequence_ = f.sequence;
  stream_ = f.stream;
  const bool transition = selected_;
  selected_ = false;
  if (tuning_.quality != f.quality) {
    SetQuality(f.quality, options);
    return true;
  }
  if (transition || reset || gap || !f.visible || !host.stable ||
      !host.moving || f.errors || f.fallbacks || f.pli || !f.complete) {
    Interrupt();
    reason_ = !f.visible     ? "hidden"
              : !host.moving ? "idle"
              : !host.stable ? "network"
                             : "recovery";
    return true;
  }
  const int fps = tuning_.fps;
  const unsigned frame_us = 1000000 / fps;
  const int capture_us = host.capture_us + host.scale_us;
  const int host_us = std::max(capture_us, host.encode_us);
  // At native resolution a 42-50 ms encode can sustain about 20 fps.
  // A burst of rate-control skips must not lock that encoder at 15 fps.
  // Keep the normal deadline for capture, decoding and presentation.
  const int encode_budget = tuning_.quality == Quality::kNative && fps == 24
                                ? 1000000 * 5 / (fps * 4)
                                : static_cast<int>(frame_us);
  const bool slow_host = host.encoded_fps * 5 < fps * 4 &&
                         (capture_us > static_cast<int>(frame_us) ||
                          host.encode_us > encode_budget);
  if (!slow_host && (f.submitted * 5 < f.complete * 4 || f.submitted < 4)) {
    Interrupt();
    reason_ = "references";
    return true;
  }
  const bool slow_decode =
      f.decoded * 5 < f.submitted * 4 && f.decode_us > frame_us;
  const bool slow_paint = f.decoded * 5 >= f.submitted * 4 &&
                          f.painted * 5 < f.decoded * 4 &&
                          f.paint_us > frame_us;
  int bottleneck = slow_host ? 1 : slow_decode ? 2 : slow_paint ? 3 : 0;
  if (stage_ != bottleneck) {
    Interrupt();
  }
  stage_ = bottleneck;
  if (stage_) {
    reason_ = stage_ == 1 ? "host" : stage_ == 2 ? "decode" : "paint";
    bad_ms_ += ms;
    if (bad_ms_ >= 3000) {
      Step(true, options);
      bad_ms_ = 0;
    }
    return true;
  }
  const bool spare = host.encoded_fps * 10 >= fps * 9 &&
                     f.submitted * 10000 >= f.duration_ms * fps * 9 &&
                     f.decoded * 10 >= f.submitted * 9 &&
                     f.painted * 10 >= f.decoded * 9 && !f.no_output &&
                     f.decode_us * 4 < frame_us * 3 &&
                     f.paint_us * 4 < frame_us * 3 &&
                     host_us * 4 < static_cast<int>(frame_us) * 3;
  spare_ms_ = spare ? spare_ms_ + ms : 0;
  reason_ = spare ? "spare" : "hold";
  if (spare_ms_ >= 15000) {
    Step(false, options);
    spare_ms_ = 0;
    reason_ = "restore";
  }
  return true;
}
}  // namespace remote_desktop
