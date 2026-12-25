#include "remote_desktop/viewer/decoder_formats.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>

#include "base/memory/raw_ptr.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/shared/runtime.h"
#include "third_party/webrtc/api/video_codecs/video_decoder.h"
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"

namespace remote_desktop {
namespace {

class SoftwareDecoder final : public webrtc::VideoDecoder,
                              private webrtc::DecodedImageCallback {
 public:
  SoftwareDecoder(DecodeCodec codec, std::unique_ptr<VideoDecoder> decoder)
      : codec_(codec), decoder_(std::move(decoder)) {}
  bool Configure(const Settings& settings) override {
    first_ = true;
    return decoder_->Configure(settings) &&
           decoder_->RegisterDecodeCompleteCallback(this) ==
               WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* cb) override {
    callback_ = cb;
    return WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t Decode(const webrtc::EncodedImage& image, int64_t time) override {
    if (!callback_ || (first_ && image.FrameType() !=
                                     webrtc::VideoFrameType::kVideoFrameKey)) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    return decoder_->Decode(image, time);
  }
  DecoderInfo GetDecoderInfo() const override {
    return decoder_->GetDecoderInfo();
  }
  int32_t Release() override {
    callback_ = nullptr;
    return decoder_->Release();
  }

 private:
  void ReportPicture() {
    if (first_) {
      Status(codec_ == DecodeCodec::kVp9
                 ? "VIDEO_DECODER codec=VP9 backend=libvpx"
                 : "VIDEO_DECODER codec=AV1 backend=dav1d");
      first_ = false;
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
  const DecodeCodec codec_;
  const std::unique_ptr<VideoDecoder> decoder_;
  raw_ptr<webrtc::DecodedImageCallback> callback_ = nullptr;
  bool first_ = true;
};

}  // namespace

std::unique_ptr<webrtc::VideoDecoder> SoftwareFallbackDecoder(
    DecodeCodec codec,
    std::unique_ptr<webrtc::VideoDecoder> decoder) {
  return std::make_unique<SoftwareDecoder>(codec, std::move(decoder));
}

webrtc::SdpVideoFormat DesktopH264Format() {
  return webrtc::SdpVideoFormat("H264", {{"packetization-mode", "1"},
                                         {"level-asymmetry-allowed", "1"},
                                         {"profile-level-id", "4d0033"}});
}

std::vector<webrtc::SdpVideoFormat> DesktopDecoderFormats(
    std::vector<webrtc::SdpVideoFormat> builtin,
    H264DecodeSupport h264,
    bool h264_only) {
  return DesktopDecoderFormats(std::move(builtin), h264, h264_only,
                               prefs::Session()[prefs::kCodec]);
}

std::vector<webrtc::SdpVideoFormat> DesktopDecoderFormats(
    std::vector<webrtc::SdpVideoFormat> builtin,
    H264DecodeSupport h264,
    bool h264_only,
    int preference) {
  const auto main = DesktopH264Format();
  if (h264_only) {
    if (h264 == H264DecodeSupport::kUnavailable) {
      return {};
    }
    return {main};
  }

  std::erase_if(builtin, [&](const auto& f) { return f.IsSameCodec(main); });
  auto av1 = std::ranges::find_if(builtin, [](const auto& f) {
    return f.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0());
  });
  auto position = builtin.begin();
  if (av1 != builtin.end()) {
    std::rotate(builtin.begin(), av1, std::next(av1));
    if (h264 == H264DecodeSupport::kSoftware) {
      ++position;
    }
  }
  if (h264 != H264DecodeSupport::kUnavailable) {
    builtin.insert(position, main);
  }
  // Only move an existing match. Keep the entire fallback order, including
  // the hardware H.264 preference, when the peer does not offer VP9.
  if (preference == prefs::kPreferH264 || preference == prefs::kPreferAV1 ||
      preference == prefs::kPreferVP9) {
    const auto wanted = preference == prefs::kPreferH264
                            ? main
                            : preference == prefs::kPreferVP9
                                  ? webrtc::SdpVideoFormat::VP9Profile0()
                                  : webrtc::SdpVideoFormat::AV1Profile0();
    auto first = std::ranges::find_if(builtin, [&](const auto& format) {
      return format.IsSameCodec(wanted);
    });
    if (first != builtin.end())
      std::rotate(builtin.begin(), first, std::next(first));
  }
  return builtin;
}

}  // namespace remote_desktop
