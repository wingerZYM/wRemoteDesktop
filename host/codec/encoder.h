#pragma once
#include <memory>

#include "remoting/codec/webrtc_video_encoder.h"

namespace remote_desktop {
// A backend can report an unsupported device at creation or on the first frame.
std::unique_ptr<remoting::WebrtcVideoEncoder> CreatePlatformHardwareEncoder(
    webrtc::VideoCodecType codec, webrtc::DesktopSize size, int fps);

// Keep the configured libaom encoder for same-profile fallback.
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateDesktopAv1Encoder(
    std::unique_ptr<remoting::WebrtcVideoEncoder> software,
    std::unique_ptr<remoting::WebrtcVideoEncoder> hardware = nullptr);
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateDesktopH264Encoder(
    std::unique_ptr<remoting::WebrtcVideoEncoder> hardware = nullptr);
}  // namespace remote_desktop
