#pragma once

#include <memory>
#include <optional>

#include "third_party/webrtc/api/video_codecs/video_decoder_factory.h"

namespace remote_desktop {
// Zero simulates a missing device; a positive count invalidates the VT session
// after that many actual hardware pictures. The product leaves this unset.
std::unique_ptr<webrtc::VideoDecoderFactory> WithMacVideoDecoders(
    std::unique_ptr<webrtc::VideoDecoderFactory> builtin,
    std::optional<unsigned> lose_after_frames_for_testing = std::nullopt);
}  // namespace remote_desktop
