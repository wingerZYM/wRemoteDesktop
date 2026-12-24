#include "remote_desktop/viewer/decoder_formats.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/shared/runtime.h"
#include "third_party/webrtc/api/video_codecs/video_decoder.h"
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"

namespace remote_desktop {
namespace {

class Vp9Decoder final : public webrtc::VideoDecoder {
 public:
  explicit Vp9Decoder(std::unique_ptr<VideoDecoder> decoder)
      : decoder_(std::move(decoder)) {}

  bool Configure(const Settings& settings) override {
    reported_ = false;
    return decoder_->Configure(settings);
  }
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* callback) override {
    return decoder_->RegisterDecodeCompleteCallback(callback);
  }
  int32_t Decode(const webrtc::EncodedImage& image, int64_t time) override {
    const int32_t result = decoder_->Decode(image, time);
    // LibvpxVp9Decoder returns NO_OUTPUT for an invisible frame.
    if (!reported_ && result == WEBRTC_VIDEO_CODEC_OK) {
      Status("VIDEO_DECODER codec=VP9 backend=libvpx");
      reported_ = true;
    }
    return result;
  }
  DecoderInfo GetDecoderInfo() const override {
    return decoder_->GetDecoderInfo();
  }
  int32_t Release() override { return decoder_->Release(); }

 private:
  const std::unique_ptr<VideoDecoder> decoder_;
  bool reported_ = false;
};

}  // namespace

std::unique_ptr<webrtc::VideoDecoder> TrackVp9Decoder(
    const webrtc::SdpVideoFormat& format,
    std::unique_ptr<webrtc::VideoDecoder> decoder) {
  if (decoder && format.IsSameCodec(webrtc::SdpVideoFormat::VP9Profile0()))
    return std::make_unique<Vp9Decoder>(std::move(decoder));
  return decoder;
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
