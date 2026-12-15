#include "remote_desktop/host/mac/viewport_frame.h"

#include <Accelerate/Accelerate.h>

#include <algorithm>
#include <cstdint>

#include "base/command_line.h"
#include "third_party/libyuv/include/libyuv/scale_argb.h"

namespace remote_desktop {
namespace {
enum class Scale { kAuto, kFit, kNative };
Scale ScaleMode() {
  static const Scale mode = [] {
    const auto option =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            "wrd-viewport-scale");
    if (option == "native") {
      return Scale::kNative;
    }
    if (option == "fit") {
      return Scale::kFit;
    }
    return Scale::kAuto;
  }();
  return mode;
}

VideoViewport Fit(VideoViewport source, VideoViewport view) {
  if (ScaleMode() == Scale::kNative || !view.valid() ||
      (source.width <= view.width && source.height <= view.height)) {
    return source;
  }
  // Preserve aspect ratio and WebRTC AV1's minimum dimension even during
  // transient, very narrow window resizes.
  const int shorter = std::min(source.width, source.height);
  if (shorter < 64)
    return source;
  view.width = std::max(view.width, (source.width * 32 + shorter - 1) / shorter);
  view.height = std::max(view.height, (source.height * 32 + shorter - 1) / shorter);
  if (ScaleMode() == Scale::kAuto && !(source.width % 4 || source.height % 4)) {
    // The half-size candidate may exceed the viewport by at most 10%.
    if (source.width / 2 <= view.width * 11 / 10 &&
        source.height / 2 <= view.height * 11 / 10 &&
        (source.width / 2 >= view.width || source.height / 2 >= view.height)) {
      return {source.width / 2, source.height / 2};
    }
  }
  const int w = std::min<int64_t>(
      view.width, int64_t{source.width} * view.height / source.height);
  const int h = std::min<int64_t>(
      view.height, int64_t{source.height} * view.width / source.width);
  return {w & ~1, h & ~1};
}
}  // namespace

bool ViewportEncodingEnabled() {
  const auto mode = base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
      "wrd-viewport-scale");
  return mode.empty() || mode == "auto" || mode == "fit" || mode == "native";
}

bool UseViewportOnRoute(bool tcp_relay) {
  const auto mode = base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
      "wrd-viewport-scale");
  return mode.empty() ? tcp_relay : ViewportEncodingEnabled();
}

int ViewportBitrateLimit(VideoViewport size, int fps) {
  // Initial screen-content budget: about 6.2 Mbps for 1080p at 30 fps.
  return std::clamp<int64_t>(
      int64_t{size.width} * size.height * std::clamp(fps, 1, 120) / 10, 500000,
      100000000);
}

std::unique_ptr<webrtc::DesktopFrame> ViewportFrames::Prepare(
    std::unique_ptr<webrtc::DesktopFrame> frame,
    VideoViewport viewport) {
  const VideoViewport source{frame->size().width(), frame->size().height()};
  const auto target = Fit(source, viewport);
  if (source == target) {
    if (last_output_ != source) {
      frame->mutable_updated_region()->SetRect(
          webrtc::DesktopRect::MakeSize(frame->size()));
    }
    last_output_ = source;
    return frame;
  }
  auto out = std::make_unique<webrtc::BasicDesktopFrame>(
      webrtc::DesktopSize(target.width, target.height));
  if (target.width * 2 == source.width && target.height * 2 == source.height) {
    if (libyuv::ARGBScale(frame->data(), frame->stride(), source.width,
                          source.height, out->data(), out->stride(),
                          target.width, target.height,
                          libyuv::kFilterBox) != 0) {
      return nullptr;
    }
  } else {
    vImage_Buffer src{frame->data(),
                      static_cast<vImagePixelCount>(source.height),
                      static_cast<vImagePixelCount>(source.width),
                      static_cast<size_t>(frame->stride())};
    vImage_Buffer dst{out->data(), static_cast<vImagePixelCount>(target.height),
                      static_cast<vImagePixelCount>(target.width),
                      static_cast<size_t>(out->stride())};
    if (vImageScale_ARGB8888(&src, &dst, nullptr,
                             kvImageHighQualityResampling) != kvImageNoError) {
      return nullptr;
    }
  }
  out->CopyFrameInfoFrom(*frame);
  auto* damage = out->mutable_updated_region();
  damage->Clear();
  if (target != last_output_) {
    damage->SetRect(webrtc::DesktopRect::MakeSize(out->size()));
  } else {
    // Include the support of the antialiasing kernel around changed pixels.
    for (webrtc::DesktopRegion::Iterator it(frame->updated_region());
         !it.IsAtEnd(); it.Advance()) {
      const auto& r = it.rect();
      damage->AddRect(webrtc::DesktopRect::MakeLTRB(
          std::max<int64_t>(
              0, int64_t{r.left()} * target.width / source.width - 5),
          std::max<int64_t>(
              0, int64_t{r.top()} * target.height / source.height - 5),
          std::min<int64_t>(
              target.width,
              int64_t{r.right()} * target.width / source.width + 6),
          std::min<int64_t>(
              target.height,
              int64_t{r.bottom()} * target.height / source.height + 6)));
    }
  }
  last_output_ = target;
  return out;
}
}  // namespace remote_desktop
