#pragma once

#include <vector>

#include "third_party/webrtc/api/video_codecs/sdp_video_format.h"

namespace remote_desktop {

enum class H264DecodeSupport { kUnavailable, kSoftware, kHardware };

webrtc::SdpVideoFormat DesktopH264Format();

// H.264 hardware wins the tie with AV1 hardware. Otherwise AV1 Profile 0
// already tries hardware first and is the preferred software fallback.
std::vector<webrtc::SdpVideoFormat> DesktopDecoderFormats(
    std::vector<webrtc::SdpVideoFormat> builtin,
    H264DecodeSupport h264,
    bool h264_only);

}  // namespace remote_desktop
