#pragma once
#include <memory>

#include "base/functional/callback.h"
#include "build/build_config.h"
#include "remoting/codec/webrtc_video_encoder.h"

namespace remote_desktop {
class H264Refresh;

// A backend can report an unsupported device at creation or on the first frame.
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateVeaEncoder(
    webrtc::VideoCodecType codec,
    webrtc::DesktopSize size,
    int fps,
    std::shared_ptr<H264Refresh> refresh = nullptr);

#if BUILDFLAG(IS_LINUX)
// Call before starting any workers, in the Host session or codec test only.
void InitializeLinuxVea();
#endif

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
// Compatibility for devices/profiles not covered by Chromium's VEA.
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateNativeHardwareEncoder(
    webrtc::VideoCodecType codec);
#endif

// The wrapper supplies its configured Chromium VPX encoder (Profile 0 only).
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateDesktopVp9Encoder(
    std::unique_ptr<remoting::WebrtcVideoEncoder> software,
    std::unique_ptr<remoting::WebrtcVideoEncoder> hardware = nullptr);

// Keep the configured libaom encoder for same-profile fallback.
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateDesktopAv1Encoder(
    std::unique_ptr<remoting::WebrtcVideoEncoder> software,
    std::unique_ptr<remoting::WebrtcVideoEncoder> hardware = nullptr);

// Create the second hardware encoder only if the first one fails.
using HardwareRetry =
    base::OnceCallback<std::unique_ptr<remoting::WebrtcVideoEncoder>()>;
std::unique_ptr<remoting::WebrtcVideoEncoder> CreateDesktopH264Encoder(
    std::unique_ptr<remoting::WebrtcVideoEncoder> hardware = nullptr,
    HardwareRetry retry = {},
    std::shared_ptr<H264Refresh> refresh = nullptr);
}  // namespace remote_desktop
