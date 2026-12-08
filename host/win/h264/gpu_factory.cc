#include "remote_desktop/host/codec/encoder.h"
#include "base/feature_list.h"
#include "base/memory/ptr_util.h"
#include "base/win/scoped_com_initializer.h"
#include "gpu/config/gpu_driver_bug_workarounds.h"
#include "gpu/config/gpu_info.h"
#include "gpu/config/gpu_preferences.h"
#include "media/base/win/mf_initializer.h"
#include "media/gpu/gpu_video_encode_accelerator_factory.h"
#include "media/gpu/windows/mf_video_encoder_switches.h"
#include "remote_desktop/host/win/h264/gpu_encoder.h"
#include "remote_desktop/host/win/h264/rate_control.h"

namespace remote_desktop {
void InitializeWindowsDesktopRateControl() {
  // Rapid bitrate and capture-rate changes can terminate the Intel MFT in
  // driver CBR mode. Chromium supplies per-frame QP to the hardware encoder.
  base::FeatureList::InitInstance(
      media::kMediaFoundationUseSWBRCForH264Desktop.name, {});
}
}  // namespace remote_desktop

namespace remoting {
std::unique_ptr<WebrtcVideoEncoder> WindowsDesktopGpuEncoder::CreateIfSupported(
    webrtc::VideoCodecType codec,
    webrtc::DesktopSize size,
    int fps) {
  const auto profile = codec == webrtc::kVideoCodecAV1
                           ? media::AV1PROFILE_PROFILE_MAIN
                           : media::H264PROFILE_MAIN;
  CHECK(codec == webrtc::kVideoCodecAV1 || codec == webrtc::kVideoCodecH264);
  base::win::ScopedCOMInitializer com(base::win::ScopedCOMInitializer::kMTA);
  if (size.is_empty() || fps <= 0 || !media::InitializeMediaFoundation()) {
    return nullptr;
  }
  const auto profiles =
      media::GpuVideoEncodeAcceleratorFactory::GetSupportedProfiles(
          gpu::GpuPreferences(), gpu::GpuDriverBugWorkarounds(),
          gpu::GPUInfo::GPUDevice());
  for (const auto& p : profiles) {
    if (p.profile == profile && !p.is_software_codec &&
        p.min_resolution.width() <= size.width() &&
        size.width() <= p.max_resolution.width() &&
        p.min_resolution.height() <= size.height() &&
        size.height() <= p.max_resolution.height() &&
        p.max_framerate_denominator &&
        static_cast<uint64_t>(fps) * p.max_framerate_denominator <=
            p.max_framerate_numerator) {
      return base::WrapUnique(new WindowsDesktopGpuEncoder(profile));
    }
  }
  return nullptr;
}
}  // namespace remoting

namespace remote_desktop {
std::unique_ptr<remoting::WebrtcVideoEncoder> CreatePlatformHardwareEncoder(
    webrtc::VideoCodecType codec, webrtc::DesktopSize size, int fps) {
  return remoting::WindowsDesktopGpuEncoder::CreateIfSupported(codec, size, fps);
}
}  // namespace remote_desktop
