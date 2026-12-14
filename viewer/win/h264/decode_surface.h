#pragma once

#include <d3d11.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <array>
#include <string>

#include "media/base/win/dxgi_device_manager.h"
#include "remote_desktop/viewer/win/h264/native_frame.h"
#include "third_party/webrtc/api/video/i420_buffer.h"
#include "third_party/webrtc/rtc_base/ref_counted_object.h"

namespace remote_desktop {

// Shares one multithread-protected D3D11 device with the MFT and Viewer.
class DecodeSurface {
 public:
  DecodeSurface();
  ~DecodeSurface();
  bool Attach(IMFTransform* transform, const GUID& profile);
  webrtc::scoped_refptr<webrtc::VideoFrameBuffer> Frame(IMFSample* sample,
                                                        int width,
                                                        int height);
  std::string AdapterName() const;

 private:
  using Slot = webrtc::RefCountedObject<Nv12Buffer>;
  std::array<webrtc::scoped_refptr<Slot>, 3> pool_;
  std::shared_ptr<std::atomic_bool> enabled_;
  scoped_refptr<media::DXGIDeviceManager> manager_;
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
};
}  // namespace remote_desktop
