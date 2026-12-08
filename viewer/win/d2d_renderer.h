#ifndef REMOTE_DESKTOP_VIEWER_WIN_D2D_RENDERER_H_
#define REMOTE_DESKTOP_VIEWER_WIN_D2D_RENDERER_H_

#include <d2d1_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>

namespace remote_desktop {

// One hardware device and one reusable BGRA upload bitmap per video window.
class D2dRenderer {
 public:
  D2dRenderer();
  ~D2dRenderer();
  D2dRenderer(const D2dRenderer&) = delete;
  D2dRenderer& operator=(const D2dRenderer&) = delete;

  HRESULT Paint(HWND hwnd,
                const RECT& video,
                const void* pixels,
                int width,
                int height,
                int stride,
                uint64_t frame_number);

 private:
  friend class D2dRendererTestApi;

  HRESULT Initialize(HWND hwnd);
  HRESULT SetTarget(UINT width, UINT height);

  Microsoft::WRL::ComPtr<IDXGISwapChain> swap_chain_;
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> source_;
  D2D1_SIZE_U target_size_{};
  uint64_t uploaded_frame_ = 0;
};

}  // namespace remote_desktop
#endif  // REMOTE_DESKTOP_VIEWER_WIN_D2D_RENDERER_H_
