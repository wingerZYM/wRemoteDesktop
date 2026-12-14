#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <memory>

#include "third_party/webrtc/api/video/video_frame_buffer.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

namespace remote_desktop {

// A GPU-only copy decouples repaint and the WebRTC render queue from the
// finite set of decoder surfaces owned by Media Foundation.
class Nv12Buffer : public webrtc::VideoFrameBuffer {
 public:
  Nv12Buffer(Microsoft::WRL::ComPtr<ID3D11Texture2D> texture,
             int width,
             int height,
             std::shared_ptr<std::atomic_bool> enabled);
  ~Nv12Buffer() override;
  Type type() const override;
  int width() const override;
  int height() const override;
  std::string storage_representation() const override;
  webrtc::scoped_refptr<webrtc::I420BufferInterface> ToI420() override;
  ID3D11Texture2D* texture() const { return texture_.Get(); }
  void DisablePresentation() { enabled_->store(false); }

 private:
  const Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
  const int width_;
  const int height_;
  const std::shared_ptr<std::atomic_bool> enabled_;
};

// Only the Windows Viewer adapter and window exchange these frames. A native
// frame carries geometry and a texture, with no addressable desktop pixels.
class NativeFrame final : public webrtc::DesktopFrame {
 public:
  ~NativeFrame() override;
  static std::unique_ptr<NativeFrame> Wrap(webrtc::VideoFrameBuffer& buffer);
  static NativeFrame* From(webrtc::DesktopFrame* frame);
  ID3D11Texture2D* texture() const { return buffer_->texture(); }
  std::unique_ptr<webrtc::DesktopFrame> Fallback();

 private:
  explicit NativeFrame(Nv12Buffer* buffer);
  webrtc::scoped_refptr<Nv12Buffer> buffer_;
};
}  // namespace remote_desktop
