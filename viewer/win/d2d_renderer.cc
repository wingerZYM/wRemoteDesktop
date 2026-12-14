#include "remote_desktop/viewer/win/d2d_renderer.h"

#include <d3d11.h>

namespace remote_desktop {
namespace {
constexpr auto kFormat = DXGI_FORMAT_B8G8R8A8_UNORM;

D2D1_BITMAP_PROPERTIES1 BitmapProperties(D2D1_BITMAP_OPTIONS options) {
  D2D1_BITMAP_PROPERTIES1 props{};
  props.pixelFormat = {kFormat, D2D1_ALPHA_MODE_IGNORE};
  props.dpiX = props.dpiY = 96;
  props.bitmapOptions = options;
  return props;
}
}  // namespace

D2dRenderer::D2dRenderer() = default;
D2dRenderer::~D2dRenderer() = default;

void D2dRenderer::Reset() {
  source_.Reset();
  context_.Reset();
  processor_.Reset();
  enumerator_.Reset();
  video_context_.Reset();
  video_.Reset();
  video_device_.Reset();
  swap_chain_.Reset();
  target_size_ = {};
  uploaded_frame_ = 0;
}

HRESULT D2dRenderer::InitializeVideo(HWND hwnd,
                                     ID3D11Device* device,
                                     const D3D11_TEXTURE2D_DESC& input,
                                     const RECT& client) {
  using Microsoft::WRL::ComPtr;
  Reset();
  video_device_ = device;
  ComPtr<ID3D11DeviceContext> context;
  device->GetImmediateContext(&context);
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIFactory> factory;
  if (FAILED(video_device_.As(&video_)) ||
      FAILED(context.As(&video_context_)) || FAILED(video_device_.As(&dxgi)) ||
      FAILED(dxgi->GetAdapter(&adapter)) ||
      FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
    return E_NOINTERFACE;
  }

  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputFrameRate = content.OutputFrameRate = {30, 1};
  content.InputWidth = input.Width;
  content.InputHeight = input.Height;
  content.OutputWidth = client.right;
  content.OutputHeight = client.bottom;
  content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  HRESULT hr = video_->CreateVideoProcessorEnumerator(&content, &enumerator_);
  if (FAILED(hr)) {
    return hr;
  }
  hr = video_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
  if (FAILED(hr)) {
    return hr;
  }

  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferDesc.Format = kFormat;
  desc.BufferDesc.Width = client.right;
  desc.BufferDesc.Height = client.bottom;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 1;
  desc.OutputWindow = hwnd;
  desc.Windowed = TRUE;
  desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  hr = factory->CreateSwapChain(device, &desc, &swap_chain_);
  if (FAILED(hr)) {
    return hr;
  }
  hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
  if (FAILED(hr)) {
    return hr;
  }
  input_size_ = {input.Width, input.Height};
  target_size_ = {content.OutputWidth, content.OutputHeight};
  auto* processor = processor_.Get();
  video_context_->VideoProcessorSetStreamAutoProcessingMode(processor, 0,
                                                            FALSE);
  video_context_->VideoProcessorSetStreamFrameFormat(
      processor, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
  D3D11_VIDEO_COLOR background{};
  background.RGBA.A = 1.f;
  video_context_->VideoProcessorSetOutputBackgroundColor(processor, FALSE,
                                                         &background);
  return S_OK;
}

HRESULT D2dRenderer::PaintNv12(HWND hwnd,
                               const RECT& video,
                               ID3D11Texture2D* texture,
                               int width,
                               int height) {
  using Microsoft::WRL::ComPtr;
  RECT client{};
  if (!GetClientRect(hwnd, &client) || IsRectEmpty(&client) ||
      IsRectEmpty(&video)) {
    return S_FALSE;
  }
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  if (desc.Format != DXGI_FORMAT_NV12 || width <= 0 || height <= 0 ||
      static_cast<UINT>(width) > desc.Width ||
      static_cast<UINT>(height) > desc.Height) {
    return E_INVALIDARG;
  }
  ComPtr<ID3D11Device> device;
  texture->GetDevice(&device);
  if (!swap_chain_ || device.Get() != video_device_.Get() ||
      input_size_.width != desc.Width || input_size_.height != desc.Height ||
      target_size_.width != static_cast<UINT>(client.right) ||
      target_size_.height != static_cast<UINT>(client.bottom)) {
    HRESULT hr = InitializeVideo(hwnd, device.Get(), desc, client);
    if (FAILED(hr)) {
      return hr;
    }
  }
  ComPtr<ID3D11VideoProcessorInputView> input;
  D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in_desc{};
  in_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
  HRESULT hr = video_->CreateVideoProcessorInputView(texture, enumerator_.Get(),
                                                     &in_desc, &input);
  if (FAILED(hr)) {
    return hr;
  }
  ComPtr<ID3D11Texture2D> back;
  hr = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back));
  if (FAILED(hr)) {
    return hr;
  }
  ComPtr<ID3D11VideoProcessorOutputView> output;
  D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out_desc{};
  out_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
  hr = video_->CreateVideoProcessorOutputView(back.Get(), enumerator_.Get(),
                                              &out_desc, &output);
  if (FAILED(hr)) {
    return hr;
  }
  // Exclude decoder padding, e.g. 1088 rows for a 1080-line picture.
  RECT source{0, 0, width, height};
  video_context_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE,
                                                    &source);
  video_context_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE,
                                                  &video);
  D3D11_VIDEO_PROCESSOR_STREAM stream{};
  stream.Enable = TRUE;
  stream.pInputSurface = input.Get();
  hr = video_context_->VideoProcessorBlt(processor_.Get(), output.Get(), 0, 1,
                                         &stream);
  return FAILED(hr) ? hr : swap_chain_->Present(0, 0);
}

HRESULT D2dRenderer::Initialize(HWND hwnd) {
  DXGI_SWAP_CHAIN_DESC desc{};
  desc.BufferDesc.Format = kFormat;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 1;
  desc.OutputWindow = hwnd;
  desc.Windowed = TRUE;
  // Blit presentation allows GDI to take over the same HWND after device loss.
  desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
  Microsoft::WRL::ComPtr<ID3D11Device> d3d;
  HRESULT hr = D3D11CreateDeviceAndSwapChain(
      nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &desc,
      &swap_chain_, &d3d, nullptr, nullptr);
  if (FAILED(hr)) {
    return hr;
  }
  Microsoft::WRL::ComPtr<IDXGIFactory> factory;
  hr = swap_chain_->GetParent(IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    return hr;
  }
  hr = factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
  if (FAILED(hr)) {
    return hr;
  }
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
  hr = d3d.As(&dxgi);
  if (FAILED(hr)) {
    return hr;
  }
  Microsoft::WRL::ComPtr<ID2D1Device> d2d;
  hr = D2D1CreateDevice(dxgi.Get(), nullptr, &d2d);
  if (FAILED(hr)) {
    return hr;
  }
  return d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context_);
}

HRESULT D2dRenderer::SetTarget(UINT width, UINT height) {
  if (target_size_.width == width && target_size_.height == height) {
    return S_OK;
  }
  context_->SetTarget(nullptr);
  HRESULT hr =
      swap_chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
  if (FAILED(hr)) {
    return hr;
  }
  Microsoft::WRL::ComPtr<IDXGISurface> surface;
  hr = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&surface));
  if (FAILED(hr)) {
    return hr;
  }
  Microsoft::WRL::ComPtr<ID2D1Bitmap1> target;
  auto props = BitmapProperties(D2D1_BITMAP_OPTIONS_TARGET |
                                D2D1_BITMAP_OPTIONS_CANNOT_DRAW);
  hr = context_->CreateBitmapFromDxgiSurface(surface.Get(), &props, &target);
  if (FAILED(hr)) {
    return hr;
  }
  context_->SetTarget(target.Get());
  context_->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
  target_size_ = {width, height};
  return S_OK;
}

HRESULT D2dRenderer::Paint(HWND hwnd,
                           const RECT& video,
                           const void* pixels,
                           int width,
                           int height,
                           int stride,
                           uint64_t frame_number) {
  RECT client{};
  if (!GetClientRect(hwnd, &client) || IsRectEmpty(&client) ||
      IsRectEmpty(&video)) {
    return S_FALSE;
  }
  if (video_device_) {
    Reset();
  }
  if (!context_) {
    HRESULT hr = Initialize(hwnd);
    if (FAILED(hr)) {
      return hr;
    }
  }
  HRESULT hr = SetTarget(client.right, client.bottom);
  if (FAILED(hr)) {
    return hr;
  }
  const D2D1_SIZE_U size{static_cast<UINT>(width), static_cast<UINT>(height)};
  if (!source_ || source_->GetPixelSize().width != size.width ||
      source_->GetPixelSize().height != size.height) {
    source_.Reset();
    auto props = BitmapProperties(D2D1_BITMAP_OPTIONS_NONE);
    hr = context_->CreateBitmap(size, pixels, stride, &props, &source_);
  } else if (frame_number != uploaded_frame_) {
    hr = source_->CopyFromMemory(nullptr, pixels, stride);
  }
  if (FAILED(hr)) {
    return hr;
  }
  uploaded_frame_ = frame_number;
  D2D1_RECT_F dest{
      static_cast<float>(video.left), static_cast<float>(video.top),
      static_cast<float>(video.right), static_cast<float>(video.bottom)};
  const bool native =
      video.right - video.left == width && video.bottom - video.top == height;
  context_->BeginDraw();
  context_->Clear(D2D1::ColorF(D2D1::ColorF::Black));
  context_->DrawBitmap(source_.Get(), &dest, 1.f,
                       native ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                              : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
                       nullptr, nullptr);
  hr = context_->EndDraw();
  return FAILED(hr) ? hr : swap_chain_->Present(0, 0);
}
}  // namespace remote_desktop
