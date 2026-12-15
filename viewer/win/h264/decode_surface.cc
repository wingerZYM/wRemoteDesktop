#include "remote_desktop/viewer/win/h264/decode_surface.h"

#include <mfapi.h>
#include <mfidl.h>

#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/strings/utf_string_conversions.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "third_party/libyuv/include/libyuv/convert_argb.h"

namespace remote_desktop {
using Microsoft::WRL::ComPtr;

namespace {
constexpr char kStorage[] = "wRD.D3D11.NV12";
constexpr uint32_t kNativeFrame = 0x77524447;
}  // namespace

DecodeSurface::DecodeSurface() {
  const auto renderer =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "viewer-renderer");
  enabled_ = std::make_shared<std::atomic_bool>(renderer != "gdi" &&
                                                renderer != "d2d");
}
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
  pool_ = {};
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

namespace {
bool ReadNv12(ID3D11Texture2D* texture,
              UINT slice,
              ComPtr<ID3D11Texture2D>& staging,
              webrtc::I420Buffer& output) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  texture->GetDevice(&device);
  device->GetImmediateContext(&context);
  D3D11_TEXTURE2D_DESC cached{};
  if (staging) {
    staging->GetDesc(&cached);
  }
  if (desc.Width != cached.Width || desc.Height != cached.Height) {
    desc.ArraySize = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(device->CreateTexture2D(&desc, nullptr,
                                       staging.ReleaseAndGetAddressOf()))) {
      return false;
    }
  }
  context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, texture, slice,
                                 nullptr);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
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
  context->Unmap(staging.Get(), 0);
  return ok;
}

}  // namespace

Nv12Buffer::Nv12Buffer(ComPtr<ID3D11Texture2D> texture,
                       int width,
                       int height,
                       std::shared_ptr<std::atomic_bool> enabled)
    : texture_(std::move(texture)),
      width_(width),
      height_(height),
      enabled_(std::move(enabled)) {}

Nv12Buffer::~Nv12Buffer() = default;
Nv12Buffer::Type Nv12Buffer::type() const {
  return Type::kNative;
}
int Nv12Buffer::width() const {
  return width_;
}
int Nv12Buffer::height() const {
  return height_;
}
NativeFrame::~NativeFrame() = default;

std::string Nv12Buffer::storage_representation() const {
  return kStorage;
}

webrtc::scoped_refptr<webrtc::I420BufferInterface> Nv12Buffer::ToI420() {
  ComPtr<ID3D11Texture2D> staging;
  auto output = webrtc::I420Buffer::Create(width_, height_);
  if (!ReadNv12(texture_.Get(), 0, staging, *output)) {
    return nullptr;
  }
  return output;
}

NativeFrame::NativeFrame(Nv12Buffer* buffer)
    : DesktopFrame({buffer->width(), buffer->height()}, 0, nullptr, nullptr),
      buffer_(buffer) {
  set_capturer_id(kNativeFrame);
  mutable_updated_region()->SetRect(webrtc::DesktopRect::MakeSize(size()));
}

std::unique_ptr<NativeFrame> NativeFrame::Wrap(
    webrtc::VideoFrameBuffer& buffer) {
  if (buffer.type() != webrtc::VideoFrameBuffer::Type::kNative ||
      buffer.storage_representation() != kStorage) {
    return nullptr;
  }
  return std::unique_ptr<NativeFrame>(
      new NativeFrame(static_cast<Nv12Buffer*>(&buffer)));
}

NativeFrame* NativeFrame::From(webrtc::DesktopFrame* frame) {
  return frame && !frame->data() && frame->capturer_id() == kNativeFrame
             ? static_cast<NativeFrame*>(frame)
             : nullptr;
}

std::unique_ptr<webrtc::DesktopFrame> NativeFrame::Fallback() {
  buffer_->DisablePresentation();
  auto yuv = buffer_->ToI420();
  if (!yuv) {
    return nullptr;
  }
  auto rgb = std::make_unique<webrtc::BasicDesktopFrame>(size());
  if (libyuv::I420ToARGB(yuv->DataY(), yuv->StrideY(), yuv->DataU(),
                         yuv->StrideU(), yuv->DataV(), yuv->StrideV(),
                         rgb->data(), rgb->stride(), size().width(),
                         size().height()) != 0) {
    return nullptr;
  }
  rgb->CopyFrameInfoFrom(*this);
  return rgb;
}

webrtc::scoped_refptr<webrtc::VideoFrameBuffer>
DecodeSurface::Frame(IMFSample* sample, int width, int height) {
  ComPtr<IMFMediaBuffer> buffer;
  ComPtr<IMFDXGIBuffer> dxgi;
  ComPtr<ID3D11Texture2D> texture;
  UINT slice = 0;
  if (FAILED(sample->GetBufferByIndex(0, &buffer)) ||
      FAILED(buffer.As(&dxgi)) ||
      FAILED(dxgi->GetResource(IID_PPV_ARGS(&texture))) ||
      FAILED(dxgi->GetSubresourceIndex(&slice))) {
    return nullptr;
  }

  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  ComPtr<ID3D11Device> owner;
  texture->GetDevice(&owner);
  if (owner.Get() != device_.Get() || desc.Format != DXGI_FORMAT_NV12 ||
      !(desc.BindFlags & D3D11_BIND_DECODER) || desc.MipLevels != 1 ||
      slice >= desc.ArraySize || desc.Width < static_cast<UINT>(width) ||
      desc.Height < static_cast<UINT>(height) || desc.Width > 8192 ||
      desc.Height > 8192) {
    return nullptr;
  }

  if (enabled_->load()) {
    for (auto& slot : pool_) {
      if (slot && !slot->HasOneRef()) {
        continue;
      }
      D3D11_TEXTURE2D_DESC cached{};
      if (slot) {
        slot->texture()->GetDesc(&cached);
      }
      if (!slot || slot->width() != width || slot->height() != height ||
          cached.Width != desc.Width || cached.Height != desc.Height) {
        desc.ArraySize = 1;
        desc.BindFlags = D3D11_BIND_DECODER;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = desc.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> copy;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &copy))) {
          enabled_->store(false);
          break;
        }
        slot = new Slot(std::move(copy), width, height, enabled_);
      }
      context_->CopySubresourceRegion(slot->texture(), 0, 0, 0, 0,
                                      texture.Get(), slice, nullptr);
      return slot;
    }
  }
  // Allocation failure, an occupied pool or a GDI Viewer uses the existing
  // staging path. Never overwrite a texture still queued for presentation.
  auto output = webrtc::I420Buffer::Create(width, height);
  if (!ReadNv12(texture.Get(), slice, staging_, *output)) {
    return nullptr;
  }
  return output;
}
}  // namespace remote_desktop
