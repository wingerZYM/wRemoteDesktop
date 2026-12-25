#pragma once

#include <memory>
#include <vector>

#include "third_party/webrtc/api/video_codecs/sdp_video_format.h"

namespace webrtc {
class VideoDecoder;
}

namespace remote_desktop {

enum class DecodeCodec { kH264, kAv1, kVp9 };

constexpr const char* DecodeCodecName(DecodeCodec codec) {
  switch (codec) {
    case DecodeCodec::kH264:
      return "H264";
    case DecodeCodec::kAv1:
      return "AV1";
    case DecodeCodec::kVp9:
      return "VP9";
  }
}

enum class H264DecodeSupport { kUnavailable, kSoftware, kHardware };

webrtc::SdpVideoFormat DesktopH264Format();

// H.264 hardware wins the tie with AV1 hardware. Otherwise AV1 Profile 0
// already tries hardware first and is the preferred software fallback.
std::vector<webrtc::SdpVideoFormat> DesktopDecoderFormats(
    std::vector<webrtc::SdpVideoFormat> builtin,
    H264DecodeSupport h264,
    bool h264_only);

// Apply preferences only to formats the local decoder actually supports.
std::vector<webrtc::SdpVideoFormat> DesktopDecoderFormats(
    std::vector<webrtc::SdpVideoFormat> builtin,
    H264DecodeSupport h264,
    bool h264_only,
    int preference);

// Require a fresh keyframe on hardware failover and report the first
// actual software picture. The caller supplies an AV1 or VP9 decoder.
std::unique_ptr<webrtc::VideoDecoder> SoftwareFallbackDecoder(
    DecodeCodec codec,
    std::unique_ptr<webrtc::VideoDecoder> decoder);

}  // namespace remote_desktop
