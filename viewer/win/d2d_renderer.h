#ifndef REMOTE_DESKTOP_VIEWER_WIN_D2D_RENDERER_H_
#define REMOTE_DESKTOP_VIEWER_WIN_D2D_RENDERER_H_

#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>

namespace remote_desktop {

// NV12 frames use the decoder device and a D3D11 video processor. CPU frames
// use a Direct2D upload bitmap. Only one swap chain owns the HWND at a time.
class D2dRenderer {
 public:
  D2dRenderer();
  ~D2dRenderer();
  D2dRenderer(const D2dRenderer&) = delete;
  D2dRenderer& operator=(const D2dRenderer&) = delete;

  HRESULT PaintNv12(HWND hwnd,
                    const RECT& video,
                    ID3D11Texture2D* texture,
                    int width,
                    int height);
  HRESULT Paint(HWND hwnd,
                const RECT& video,
                const void* pixels,
                int width,
                int height,
                int stride,
                uint64_t frame_number);

 private:
  friend class D2dRendererTestApi;

  void Reset();
  HRESULT Initialize(HWND hwnd);
  HRESULT InitializeVideo(HWND hwnd,
                          ID3D11Device* device,
                          const D3D11_TEXTURE2D_DESC& input,
                          const RECT& client);
  HRESULT SetTarget(UINT width, UINT height);

  Microsoft::WRL::ComPtr<ID3D11Device> video_device_;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
  D2D1_SIZE_U input_size_{};
  Microsoft::WRL::ComPtr<IDXGISwapChain> swap_chain_;
  Microsoft::WRL::ComPtr<ID2D1DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> source_;
  D2D1_SIZE_U target_size_{};
  uint64_t uploaded_frame_ = 0;
};

}  // namespace remote_desktop
#endif  // REMOTE_DESKTOP_VIEWER_WIN_D2D_RENDERER_H_
