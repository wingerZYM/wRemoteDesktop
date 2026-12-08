#pragma once

#include <d3d11.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <string>

#include "media/base/win/dxgi_device_manager.h"
#include "third_party/webrtc/api/video/i420_buffer.h"

namespace remote_desktop {

// Shares a hardware-only D3D11 device with the MFT and reads the decoder's
// NV12 surface into the I420 buffer consumed by the existing Viewer pipeline.
class DecodeSurface {
 public:
  DecodeSurface();
  ~DecodeSurface();
  bool Attach(IMFTransform* transform, const GUID& profile);
  bool Read(IMFSample* sample, webrtc::I420Buffer& output);
  std::string AdapterName() const;

 private:
  scoped_refptr<media::DXGIDeviceManager> manager_;
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
};
}  // namespace remote_desktop
