#include "remote_desktop/viewer/win/h264/decode_surface.h"

#include <mfapi.h>
#include <mfidl.h>

#include "base/compiler_specific.h"
#include "base/strings/utf_string_conversions.h"
#include "third_party/libyuv/include/libyuv/convert.h"

namespace remote_desktop {
using Microsoft::WRL::ComPtr;

DecodeSurface::DecodeSurface() = default;
DecodeSurface::~DecodeSurface() = default;

bool DecodeSurface::Attach(IMFTransform* transform, const GUID& profile) {
  ComPtr<IMFAttributes> attributes;
  if (FAILED(transform->GetAttributes(&attributes)) ||
      !MFGetAttributeUINT32(attributes.Get(), MF_SA_D3D11_AWARE, FALSE)) {
    return false;
  }
  auto manager = media::DXGIDeviceManager::Create({});
  if (!manager) {
    return false;
  }
  auto device = manager->GetDevice();
  ComPtr<ID3D11VideoDevice> video;
  BOOL supported = FALSE;
  if (!device || FAILED(device.As(&video)) ||
      FAILED(video->CheckVideoDecoderFormat(&profile, DXGI_FORMAT_NV12,
                                            &supported)) ||
      !supported ||
      FAILED(transform->ProcessMessage(
          MFT_MESSAGE_SET_D3D_MANAGER,
          reinterpret_cast<ULONG_PTR>(
              manager->GetMFDXGIDeviceManager().Get())))) {
    return false;
  }
  manager_ = std::move(manager);
  device_ = std::move(device);
  device_->GetImmediateContext(&context_);
  staging_.Reset();
  return true;
}

std::string DecodeSurface::AdapterName() const {
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC desc{};
  if (FAILED(device_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
      FAILED(adapter->GetDesc(&desc))) {
    return "unknown";
  }
  return base::WideToUTF8(desc.Description);
}

bool DecodeSurface::Read(IMFSample* sample, webrtc::I420Buffer& output) {
  ComPtr<IMFMediaBuffer> buffer;
  ComPtr<IMFDXGIBuffer> dxgi;
  ComPtr<ID3D11Texture2D> texture;
  UINT slice = 0;
  if (FAILED(sample->GetBufferByIndex(0, &buffer)) ||
      FAILED(buffer.As(&dxgi)) ||
      FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture))) ||
      FAILED(dxgi->GetSubresourceIndex(&slice))) {
    return false;
  }

  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  ComPtr<ID3D11Device> owner;
  texture->GetDevice(&owner);
  if (owner.Get() != device_.Get() || desc.Format != DXGI_FORMAT_NV12 ||
      !(desc.BindFlags & D3D11_BIND_DECODER) || desc.MipLevels != 1 ||
      slice >= desc.ArraySize ||
      desc.Width < static_cast<UINT>(output.width()) ||
      desc.Height < static_cast<UINT>(output.height()) || desc.Width > 8192 ||
      desc.Height > 8192) {
    return false;
  }

  D3D11_TEXTURE2D_DESC cached{};
  if (staging_) {
    staging_->GetDesc(&cached);
  }
  if (desc.Width != cached.Width || desc.Height != cached.Height) {
    desc.ArraySize = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr,
                                        staging_.ReleaseAndGetAddressOf()))) {
      return false;
    }
  }
  context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, texture.Get(),
                                  slice, nullptr);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
    return false;
  }
  const auto* y = static_cast<const uint8_t*>(mapped.pData);
  // SAFETY: A mapped NV12 surface stores its UV plane after Height luma
  // rows, including the driver's row padding. The visible crop fits above.
  bool ok = mapped.RowPitch >= desc.Width && mapped.RowPitch <= INT_MAX &&
            libyuv::NV12ToI420(
                y, mapped.RowPitch,
                UNSAFE_BUFFERS(y + static_cast<size_t>(mapped.RowPitch) *
                                       desc.Height),
                mapped.RowPitch, output.MutableDataY(), output.StrideY(),
                output.MutableDataU(), output.StrideU(), output.MutableDataV(),
                output.StrideV(), output.width(), output.height()) == 0;
  context_->Unmap(staging_.Get(), 0);
  return ok;
}
}  // namespace remote_desktop
