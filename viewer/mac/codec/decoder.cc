#include "remote_desktop/viewer/mac/codec/decoder.h"

#include <utility>

#include "base/command_line.h"
#include "base/memory/raw_ptr.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "remote_desktop/viewer/mac/codec/vt_session.h"
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"

namespace remote_desktop {
namespace {
class MacDecoder final : public webrtc::VideoDecoder,
                         private webrtc::DecodedImageCallback {
 public:
  MacDecoder(DecodeCodec codec,
             std::unique_ptr<webrtc::VideoDecoder> software,
             std::optional<unsigned> lose_after)
      : codec_(codec),
        software_(std::move(software)),
        lose_after_(lose_after) {}
  ~MacDecoder() override { Release(); }
  bool Configure(const Settings& settings) override {
    auto* callback = callback_.get();
    Release();
    callback_ = callback;
    settings_ = settings;
    hardware_ = true;
    vt_ = std::make_unique<MacVTDecodeSession>(codec_, true);
    return (vt_->Supported() && lose_after_ != 0) ||
           UseSoftware("unavailable", 0);
  }
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* cb) override {
    callback_ = cb;
    return WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t Decode(const webrtc::EncodedImage& image,
                 int64_t render_time) override {
    if (!callback_ || !image.size()) {
      return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
    }
    const bool key =
        image.FrameType() == webrtc::VideoFrameType::kVideoFrameKey;
    if (need_key_ && !key) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (vt_) {
      if (hardware_ && lose_after_ == frames_) {
        vt_->InvalidateForTesting();
      }
      OSStatus status;
      if (DecodeVideoToolbox(image, status)) {
        return WEBRTC_VIDEO_CODEC_OK;
      }
      if (!hardware_) {
        Status(
            "VIDEO_DECODER_ERROR codec=H264 backend=VideoToolbox-software "
            "status=" +
            std::to_string(status));
        need_key_ = true;
        return WEBRTC_VIDEO_CODEC_ERROR;
      }
      if (!UseSoftware("decode-error", status) || !key) {
        return WEBRTC_VIDEO_CODEC_ERROR;  // WebRTC requests a new keyframe.
      }
    }
    if (vt_) {
      OSStatus status;
      return DecodeVideoToolbox(image, status) ? WEBRTC_VIDEO_CODEC_OK
                                               : WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (!sw_ready_) {
      return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
    }
    const int32_t rv = software_->Decode(image, render_time);
    need_key_ = rv < 0;
    return rv;
  }
  DecoderInfo GetDecoderInfo() const override {
    if (vt_) {
      return {hardware_ ? "VideoToolbox-hardware" : "VideoToolbox-software",
              hardware_ && frames_ != 0};
    }
    return software_ ? software_->GetDecoderInfo() : DecoderInfo{};
  }
  int32_t Release() override {
    vt_.reset();
    if (sw_ready_) {
      software_->Release();
    }
    sw_ready_ = false;
    need_key_ = true;
    frames_ = 0;
    callback_ = nullptr;
    return WEBRTC_VIDEO_CODEC_OK;
  }

 private:
  bool DecodeVideoToolbox(const webrtc::EncodedImage& image, OSStatus& status) {
    auto pixels = vt_->Decode(image, status);
    if (!pixels) {
      return false;
    }
    std::optional<webrtc::ColorSpace> color;
    if (image.ColorSpace()) {
      color = *image.ColorSpace();
      color->set_range_from_uint8(
          static_cast<uint8_t>(webrtc::ColorSpace::RangeID::kLimited));
    }
    auto frame = webrtc::VideoFrame::Builder()
                     .set_video_frame_buffer(std::move(pixels))
                     .set_rtp_timestamp(image.RtpTimestamp())
                     .set_rotation(image.rotation())
                     .set_color_space(color)
                     .build();
    need_key_ = false;
    Decoded(frame);
    return true;
  }
  bool UseSoftware(const char* reason, OSStatus status) {
    vt_.reset();
    frames_ = 0;
    need_key_ = true;
    Status(std::string("VIDEO_DECODER_FALLBACK codec=") + Codec() +
           " reason=" + reason + " status=" + std::to_string(status));
    hardware_ = false;
    if (codec_ == DecodeCodec::kH264) {
      vt_ = std::make_unique<MacVTDecodeSession>(DecodeCodec::kH264, false);
      return true;
    }
    sw_ready_ = software_->Configure(settings_);
    return sw_ready_ && software_->RegisterDecodeCompleteCallback(this) ==
                            WEBRTC_VIDEO_CODEC_OK;
  }
  void ReportPicture() {
    if (frames_++ == 0) {
      Status(std::string("VIDEO_DECODER codec=") + Codec() + " backend=" +
             (hardware_
                  ? "VideoToolbox-hardware"
                  : (codec_ == DecodeCodec::kVp9   ? "libvpx"
                     : codec_ == DecodeCodec::kAv1 ? "dav1d"
                                                   : "VideoToolbox-software")));
    }
  }
  int32_t Decoded(webrtc::VideoFrame& frame) override {
    ReportPicture();
    return callback_->Decoded(frame);
  }
  void Decoded(webrtc::VideoFrame& frame,
               std::optional<int32_t> decode_time_ms,
               std::optional<uint8_t> qp) override {
    // libvpx supplies the quantizer through this overload. Keep it available
    // to WebRTC after a hardware-to-software handoff.
    ReportPicture();
    callback_->Decoded(frame, decode_time_ms, qp);
  }
  const char* Codec() const { return DecodeCodecName(codec_); }
  const DecodeCodec codec_;
  const std::unique_ptr<webrtc::VideoDecoder> software_;
  const std::optional<unsigned> lose_after_;
  std::unique_ptr<MacVTDecodeSession> vt_;
  Settings settings_;
  raw_ptr<webrtc::DecodedImageCallback> callback_ = nullptr;
  unsigned frames_ = 0;
  bool hardware_ = false;
  bool sw_ready_ = false;
  bool need_key_ = true;
};

class Factory final : public webrtc::VideoDecoderFactory {
 public:
  Factory(std::unique_ptr<webrtc::VideoDecoderFactory> builtin,
          std::optional<unsigned> lose_after)
      : builtin_(std::move(builtin)),
        lose_after_(lose_after),
        h264_support_(VTIsHardwareDecodeSupported(kCMVideoCodecType_H264)
                          ? H264DecodeSupport::kHardware
                          : H264DecodeSupport::kSoftware),
        h264_only_(base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
                       "viewer-video-codec") == "h264") {
    if (h264_only_) {
      Status("VIDEO_DECODER_FORMATS H264_ONLY");
    }
  }
  std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override {
    return DesktopDecoderFormats(builtin_->GetSupportedFormats(), h264_support_,
                                 h264_only_);
  }
  std::unique_ptr<webrtc::VideoDecoder> Create(
      const webrtc::Environment& env,
      const webrtc::SdpVideoFormat& format) override {
    if (format.IsSameCodec(DesktopH264Format())) {
      return std::make_unique<MacDecoder>(DecodeCodec::kH264, nullptr,
                                          lose_after_);
    }
    if (h264_only_) {
      return nullptr;
    }
    auto decoder = builtin_->Create(env, format);
    if (decoder && format.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0())) {
      return std::make_unique<MacDecoder>(DecodeCodec::kAv1, std::move(decoder),
                                          lose_after_);
    }
    if (decoder && format.IsSameCodec(webrtc::SdpVideoFormat::VP9Profile0())) {
      return std::make_unique<MacDecoder>(DecodeCodec::kVp9, std::move(decoder),
                                          lose_after_);
    }
    return decoder;
  }

 private:
  std::unique_ptr<webrtc::VideoDecoderFactory> builtin_;
  const std::optional<unsigned> lose_after_;
  const H264DecodeSupport h264_support_;
  const bool h264_only_;
};
}  // namespace
std::unique_ptr<webrtc::VideoDecoderFactory> WithMacVideoDecoders(
    std::unique_ptr<webrtc::VideoDecoderFactory> builtin,
    std::optional<unsigned> lose_after_frames_for_testing) {
  return std::make_unique<Factory>(std::move(builtin),
                                   lose_after_frames_for_testing);
}
}  // namespace remote_desktop
