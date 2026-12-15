#include "remote_desktop/host/win/h264/rate_control.h"

#include "base/feature_list.h"
#include "media/base/media_switches.h"
#include "media/gpu/windows/mf_video_encoder_switches.h"

namespace remote_desktop {
void InitializeWindowsDesktopRateControl() {
  // Rapid bitrate and capture-rate changes can terminate the Intel MFT in
  // driver CBR mode. Chromium supplies per-frame QP to the hardware encoder.
  // This standalone Host has no browser GPU process to supply an adapter
  // LUID. Select the Media Foundation VEA without probing D3D12 with a null ID.
  base::FeatureList::InitInstance(
      media::kMediaFoundationUseSWBRCForH264Desktop.name,
      media::kD3D12VideoEncodeAccelerator.name);
}
}  // namespace remote_desktop
