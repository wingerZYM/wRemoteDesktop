#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/viewer/decoder_formats.h"

#include <algorithm>
#include <iterator>

namespace remote_desktop {

webrtc::SdpVideoFormat DesktopH264Format() {
  return webrtc::SdpVideoFormat("H264", {{"packetization-mode", "1"},
                                         {"level-asymmetry-allowed", "1"},
                                         {"profile-level-id", "4d0033"}});
}

std::vector<webrtc::SdpVideoFormat> DesktopDecoderFormats(
    std::vector<webrtc::SdpVideoFormat> builtin,
    H264DecodeSupport h264,
    bool h264_only) {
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
  // A preference changes offer order without removing the fallback.
  const auto preference = prefs::Session()[prefs::kCodec];
  if (preference) {
    const auto wanted = preference == 1 ? main : webrtc::SdpVideoFormat::AV1Profile0();
    auto first = std::ranges::find_if(builtin, [&](const auto& format) {
      return format.IsSameCodec(wanted);
    });
    if (first != builtin.end())
      std::rotate(builtin.begin(), first, std::next(first));
  }
  return builtin;
}

}  // namespace remote_desktop
