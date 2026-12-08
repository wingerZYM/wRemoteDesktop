#pragma once

#include <memory>
#include <optional>

#include "third_party/webrtc/api/video_codecs/video_decoder_factory.h"

namespace remote_desktop {
// A test can deny hardware at startup (zero) or stop a real VA pipeline after
// a specified number of delivered pictures. The product leaves this unset.
std::unique_ptr<webrtc::VideoDecoderFactory> WithLinuxVideoDecoders(
    std::unique_ptr<webrtc::VideoDecoderFactory> builtin,
    std::optional<unsigned> stop_after_frames_for_testing = std::nullopt);
}  // namespace remote_desktop
