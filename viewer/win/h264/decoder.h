#pragma once

#include <cstdint>
#include <memory>

#include "third_party/webrtc/api/video_codecs/video_decoder_factory.h"

namespace remote_desktop {
std::unique_ptr<webrtc::VideoDecoderFactory> WithWindowsVideoDecoders(
    std::unique_ptr<webrtc::VideoDecoderFactory> fallback,
    uint32_t lose_after_frames_for_testing = 0);
}  // namespace remote_desktop
