#pragma once

#include <memory>
#include <vector>

#include "third_party/webrtc/api/video_codecs/sdp_video_format.h"

namespace webrtc {
class VideoDecoder;
}

namespace remote_desktop {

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

// Leave the built-in decoder and its frame callbacks intact. Report the VP9
// software path only when libvpx returns its first decoded picture.
std::unique_ptr<webrtc::VideoDecoder> TrackVp9Decoder(
    const webrtc::SdpVideoFormat& format,
    std::unique_ptr<webrtc::VideoDecoder> decoder);

}  // namespace remote_desktop
