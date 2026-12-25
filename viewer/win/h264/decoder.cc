#include "remote_desktop/viewer/win/h264/decoder.h"

#include <codecapi.h>
// dxva.h needs the D3D9 types and the SDK GUID definitions in this order.
// clang-format off
#include <d3d9.h>
#include <initguid.h>
#include <dxva.h>
// clang-format on
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/win/scoped_co_mem.h"
#include "base/win/scoped_com_initializer.h"
#include "media/base/win/mf_helpers.h"
#include "media/base/win/mf_initializer.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/video_measurements.h"
#include "remote_desktop/shared/vp9.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "remote_desktop/viewer/win/h264/decode_surface.h"
#include "third_party/dav1d/libdav1d/include/dav1d/dav1d.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "third_party/webrtc/api/video/i420_buffer.h"
#include "third_party/webrtc/modules/video_coding/include/video_error_codes.h"
#include "third_party/webrtc/rtc_base/thread.h"

namespace remote_desktop {
namespace {
using Microsoft::WRL::ComPtr;
constexpr UINT32 kMaxDimension = 8192;
constexpr UINT32 kMaxPixels = 8192 * 4320;

ComPtr<IMFTransform> NewDecoder(DecodeCodec codec, DecodeSurface* surface) {
  ComPtr<IMFTransform> result;
  if (!media::InitializeMediaFoundation()) {
    return nullptr;
  }
  if (codec != DecodeCodec::kH264) {
    const bool vp9 = codec == DecodeCodec::kVp9;
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Video,
                                 vp9 ? MFVideoFormat_VP90 : MFVideoFormat_AV1};
    base::win::ScopedCoMem<IMFActivate*> activations;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                         MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
                             MFT_ENUM_FLAG_SORTANDFILTER,
                         &input, nullptr, &activations, &count))) {
      return nullptr;
    }
    // SAFETY: MFTEnumEx returns count referenced activations in this array.
    for (auto* entry : UNSAFE_BUFFERS(base::span(activations.get(), count))) {
      if (!result) {
        ComPtr<IMFTransform> candidate;
        if (SUCCEEDED(entry->ActivateObject(IID_PPV_ARGS(&candidate))) &&
            surface->Attach(candidate.Get(), vp9 ? DXVA_ModeVP9_VLD_Profile0
                                                 : DXVA_ModeAV1_VLD_Profile0)) {
          result = std::move(candidate);
        }
      }
      entry->Release();
    }
  } else {
    CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                     IID_PPV_ARGS(&result));
    if (surface && result &&
        !surface->Attach(result.Get(), D3D11_DECODER_PROFILE_H264_VLD_NOFGT)) {
      return nullptr;
    }
  }
  return result;
}

class Decoder final : public webrtc::VideoDecoder {
 public:
  Decoder(DecodeCodec codec, bool hardware)
      : codec_(codec), hardware_(hardware) {}
  ~Decoder() override { Release(); }
  uint64_t frames() const { return frames_; }
  DecoderInfo GetDecoderInfo() const override {
    DecoderInfo info;
    info.implementation_name =
        hardware_ ? "MediaFoundation D3D11" : "MediaFoundation software";
    info.is_hardware_accelerated = hardware_ && frames_ != 0;
    return info;
  }
  bool Configure(const Settings&) override {
    StopWorker();
    worker_ = webrtc::Thread::Create();
    worker_->SetName("Viewer MF decoder", this);
    if (!worker_->Start()) {
      worker_.reset();
      return false;
    }
    if (!worker_->BlockingCall([this] { return ConfigureOnMta(); })) {
      StopWorker();
      return false;
    }
    return true;
  }

 private:
  bool ConfigureOnMta() {
    com_ = std::make_unique<base::win::ScopedCOMInitializer>(
        base::win::ScopedCOMInitializer::kMTA);
    if (!com_->Succeeded()) {
      return false;
    }
    ticks_ = 0;
    pending_times_.clear();
    if (hardware_) {
      surface_ = std::make_unique<DecodeSurface>();
    }
    decoder_ = NewDecoder(codec_, surface_.get());
    if (!decoder_) {
      return false;
    }
    started_ = false;
    width_ = height_ = 0;
    frames_ = 0;
    return codec_ != DecodeCodec::kH264 || StartStream(0, 0);
  }

 private:
  bool StartStream(UINT32 width, UINT32 height) {
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(decoder_->GetAttributes(&attrs))) {
      attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }
    ComPtr<IMFMediaType> input;
    if (FAILED(MFCreateMediaType(&input)) ||
        FAILED(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(input->SetGUID(MF_MT_SUBTYPE, codec_ == DecodeCodec::kVp9
                                                 ? MFVideoFormat_VP90
                                             : codec_ == DecodeCodec::kAv1
                                                 ? MFVideoFormat_AV1
                                                 : MFVideoFormat_H264)) ||
        (width && FAILED(MFSetAttributeSize(input.Get(), MF_MT_FRAME_SIZE,
                                            width, height))) ||
        FAILED(decoder_->SetInputType(0, input.Get(), 0))) {
      return false;
    }
    ComPtr<ICodecAPI> api;
    if (SUCCEEDED(decoder_.As(&api))) {
      VARIANT on{};
      // The Microsoft H.264 decoder specifically expects VT_UI4 here.
      on.vt = VT_UI4;
      on.ulVal = 1;
      HRESULT low_hr = api->SetValue(&CODECAPI_AVLowLatencyMode, &on);
      if (codec_ != DecodeCodec::kH264 && FAILED(low_hr)) {
        on.vt = VT_BOOL;
        on.boolVal = VARIANT_TRUE;
        low_hr = api->SetValue(&CODECAPI_AVLowLatencyMode, &on);
      }
      if (FAILED(low_hr) && codec_ == DecodeCodec::kH264) {
        return false;
      }
    }
    width_ = height_ = 0;
    frames_ = 0;
    // H.264 can discover its size from the SPS. AV1 and VP9 require the
    // sequence dimensions on its input type before accepting the first frame.
    started_ = SUCCEEDED(decoder_->ProcessMessage(
                   MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) &&
               SUCCEEDED(decoder_->ProcessMessage(
                   MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    return started_;
  }

 public:
  int32_t Decode(const webrtc::EncodedImage& image, int64_t) override {
    if (!worker_ || !callback_) {
      return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
    }
    // MF and D3D stay on their MTA. Deliver callbacks synchronously on the
    // WebRTC decode sequence, including any delayed output drained this call.
    std::vector<webrtc::VideoFrame> pictures;
    const int32_t result =
        worker_->BlockingCall([&] { return DecodeOnMta(image, pictures); });
    for (auto& frame : pictures) {
      callback_->Decoded(frame);
    }
    return result;
  }

 private:
  int32_t DecodeOnMta(const webrtc::EncodedImage& image,
                      std::vector<webrtc::VideoFrame>& pictures) {
    if (!decoder_ || !image.size() || image.size() > 32u * 1024 * 1024) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (!started_ && codec_ == DecodeCodec::kVp9) {
      auto header = Vp9PictureParser().Parse(image.data(), image.size());
      if (!header || !header->is_keyframe ||
          !StartStream(header->frame_width, header->frame_height) ||
          !SetOutput(header->frame_width, header->frame_height)) {
        return WEBRTC_VIDEO_CODEC_ERROR;
      }
    } else if (!started_) {
      Dav1dSequenceHeader seq{};
      if (dav1d_parse_sequence_header(&seq, image.data(), image.size()) < 0 ||
          seq.max_width <= 0 || seq.max_height <= 0 ||
          seq.max_width > static_cast<int>(kMaxDimension) ||
          seq.max_height > static_cast<int>(kMaxDimension) ||
          seq.max_width * seq.max_height > static_cast<int>(kMaxPixels) ||
          seq.hbd != 0 || seq.layout != DAV1D_PIXEL_LAYOUT_I420 ||
          !StartStream(seq.max_width, seq.max_height) ||
          !SetOutput(seq.max_width, seq.max_height)) {
        return WEBRTC_VIDEO_CODEC_ERROR;
      }
    }
    const DWORD size = static_cast<DWORD>(image.size());
    auto sample = media::CreateEmptySampleWithBuffer(size, 0);
    ComPtr<IMFMediaBuffer> buffer;
    BYTE* bytes = nullptr;
    if (!sample || FAILED(sample->GetBufferByIndex(0, &buffer)) ||
        FAILED(buffer->Lock(&bytes, nullptr, nullptr))) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    // SAFETY: both the sample buffer and the encoded image contain size bytes.
    UNSAFE_BUFFERS(
        base::span(bytes, size).copy_from(base::span(image.data(), size)));
    buffer->Unlock();
    // Desktop RTP uses a 90 kHz clock. Unsigned subtraction also handles
    // wraparound after an idle desktop with no intermediate pictures.
    const uint32_t delta = image.RtpTimestamp() - static_cast<uint32_t>(ticks_);
    if (ticks_ > INT64_MAX / 1000 - delta) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    ticks_ += delta;
    const LONGLONG time = ticks_ * 1000 / 9;
    if (FAILED(buffer->SetCurrentLength(size)) ||
        FAILED(sample->SetSampleTime(time))) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (!width_ && image._encodedWidth && image._encodedHeight) {
      if (!SetOutput(image._encodedWidth, image._encodedHeight)) {
        return WEBRTC_VIDEO_CODEC_ERROR;
      }
    }
    if (image.FrameType() == webrtc::VideoFrameType::kVideoFrameKey) {
      sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    }
    HRESULT hr = decoder_->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_TRANSFORM_TYPE_NOT_SET && !width_) {
      if (!SetOutput(0, 0)) {
        return WEBRTC_VIDEO_CODEC_ERROR;
      }
      hr = decoder_->ProcessInput(0, sample.Get(), 0);
    }
    if (FAILED(hr)) {
      LOG(ERROR) << "MF video input " << std::hex << hr;
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    // Keep a bounded history in case the MFT delays or drops an input.
    if (pending_times_.size() == 32) {
      pending_times_.pop_front();
    }
    pending_times_.push_back({time, image.RtpTimestamp()});
    if (!width_ && !SetOutput(0, 0)) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    if (!Drain(pictures)) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    return WEBRTC_VIDEO_CODEC_OK;
  }

 public:
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* callback) override {
    callback_ = callback;
    return WEBRTC_VIDEO_CODEC_OK;
  }
  int32_t Release() override {
    StopWorker();
    callback_ = nullptr;
    return WEBRTC_VIDEO_CODEC_OK;
  }

 private:
  void StopWorker() {
    if (worker_) {
      worker_->BlockingCall([this] {
        decoder_.Reset();
        surface_.reset();
        com_.reset();
      });
      worker_.reset();
    }
  }

  bool SetOutput(UINT32 initial_width, UINT32 initial_height) {
    ComPtr<IMFMediaType> type;
    for (DWORD index = 0; SUCCEEDED(decoder_->GetOutputAvailableType(
             0, index, type.ReleaseAndGetAddressOf()));
         ++index) {
      GUID subtype{};
      if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
          subtype != MFVideoFormat_NV12) {
        continue;
      }
      UINT32 w = initial_width, h = initial_height;
      if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h))) {
        w = initial_width;
        h = initial_height;
      }
      if (w > kMaxDimension || h > kMaxDimension || w * h > kMaxPixels) {
        return false;
      }
      if (FAILED(decoder_->SetOutputType(0, type.Get(), 0))) {
        return false;
      }
      width_ = w;
      height_ = h;
      return true;
    }
    return false;
  }
  bool Drain(std::vector<webrtc::VideoFrame>& pictures) {
    bool changed = false;
    for (;;) {
      MFT_OUTPUT_STREAM_INFO info{};
      if (FAILED(decoder_->GetOutputStreamInfo(0, &info)) ||
          info.cbSize > 4u * kMaxPixels) {
        return false;
      }
      ComPtr<IMFSample> sample;
      if (!(info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
        if (!info.cbSize || info.cbAlignment > INT_MAX) {
          return false;
        }
        sample =
            media::CreateEmptySampleWithBuffer(info.cbSize, info.cbAlignment);
        if (!sample) {
          return false;
        }
      }
      MFT_OUTPUT_DATA_BUFFER output{};
      output.pSample = sample.Get();
      DWORD status = 0;
      HRESULT hr = decoder_->ProcessOutput(0, 1, &output, &status);
      if (output.pEvents) {
        output.pEvents->Release();
      }
      if (!sample) {
        sample.Attach(output.pSample);
      }
      if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
        return true;
      }
      if ((hr == MF_E_TRANSFORM_STREAM_CHANGE ||
           hr == MF_E_TRANSFORM_TYPE_NOT_SET) &&
          !changed) {
        if (!SetOutput(0, 0)) {
          return false;
        }
        changed = true;
        continue;
      }
      if (FAILED(hr) || !sample || !Deliver(sample.Get(), pictures)) {
        LOG(ERROR) << "MF video output " << std::hex << hr << " size=" << width_
                   << "x" << height_;
        return false;
      }
    }
  }
  bool Deliver(IMFSample* sample, std::vector<webrtc::VideoFrame>& pictures) {
    ComPtr<IMFMediaType> type;
    LONGLONG time = 0;
    if (!width_ || !height_ ||
        FAILED(decoder_->GetOutputCurrentType(0, &type)) ||
        FAILED(sample->GetSampleTime(&time))) {
      return false;
    }
    auto stamp = std::ranges::find(pending_times_, time, &SampleTime::mf);
    if (stamp == pending_times_.end()) {
      return false;
    }
    MFVideoArea area{};
    UINT32 read = 0;
    UINT32 w = width_, h = height_;
    if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE,
                                reinterpret_cast<UINT8*>(&area), sizeof(area),
                                &read))) {
      if (read != sizeof(area) || area.OffsetX.value || area.OffsetY.value ||
          area.OffsetX.fract || area.OffsetY.fract || area.Area.cx <= 0 ||
          area.Area.cy <= 0 || static_cast<UINT32>(area.Area.cx) > w ||
          static_cast<UINT32>(area.Area.cy) > h) {
        return false;
      }
      w = area.Area.cx;
      h = area.Area.cy;
    }
    webrtc::scoped_refptr<webrtc::VideoFrameBuffer> pixels;
    if (hardware_) {
      pixels = surface_->Frame(sample, w, h);
      if (!pixels)
        return false;
    } else {
      auto i420 = webrtc::I420Buffer::Create(w, h);
      if (!ReadSystemMemory(sample, type.Get(), i420.get()))
        return false;
      pixels = std::move(i420);
    }
    auto frame = webrtc::VideoFrame::Builder()
                     .set_video_frame_buffer(std::move(pixels))
                     .set_rtp_timestamp(stamp->rtp)
                     .build();
    pending_times_.erase(stamp);
    pictures.push_back(std::move(frame));
    if (++frames_ == 1) {
      Status(std::string("VIDEO_DECODER codec=") + (DecodeCodecName(codec_)) +
             (hardware_ ? " backend=D3D11 surface=NV12-decoder adapter=" +
                              surface_->AdapterName()
                        : " backend=MediaFoundation-software"));
    }
    return true;
  }
  bool ReadSystemMemory(IMFSample* sample,
                        IMFMediaType* type,
                        webrtc::I420Buffer* i420) {
    const UINT32 row_bytes = ((width_ + 1) / 2) * 2;
    const UINT32 pitch =
        MFGetAttributeUINT32(type, MF_MT_DEFAULT_STRIDE, row_bytes);
    if (pitch < row_bytes || pitch > 4 * kMaxDimension) {
      return false;
    }
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) {
      return false;
    }
    const int w = i420->width(), h = i420->height();
    BYTE* data = nullptr;
    DWORD length = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &length))) {
      return false;
    }
    const size_t y_bytes = static_cast<size_t>(pitch) * height_;
    const size_t needed = y_bytes + static_cast<size_t>(pitch) * ((h + 1) / 2);
    if (length < needed) {
      buffer->Unlock();
      return false;
    }
    // SAFETY: length covers the Y plane and all accessed UV rows.
    int rv = libyuv::NV12ToI420(data, pitch, UNSAFE_BUFFERS(data + y_bytes),
                                pitch, i420->MutableDataY(), i420->StrideY(),
                                i420->MutableDataU(), i420->StrideU(),
                                i420->MutableDataV(), i420->StrideV(), w, h);
    buffer->Unlock();
    return rv == 0;
  }
  const DecodeCodec codec_;
  const bool hardware_;
  std::unique_ptr<webrtc::Thread> worker_;
  std::unique_ptr<base::win::ScopedCOMInitializer> com_;
  struct SampleTime {
    LONGLONG mf;
    uint32_t rtp;
  };
  int64_t ticks_ = 0;
  std::deque<SampleTime> pending_times_;
  std::unique_ptr<DecodeSurface> surface_;
  ComPtr<IMFTransform> decoder_;
  raw_ptr<webrtc::DecodedImageCallback> callback_ = nullptr;
  UINT32 width_ = 0, height_ = 0;
  bool started_ = false;
  std::atomic<uint64_t> frames_{0};
};

// A newly started software decoder needs an independent reference frame.
// Preserve the negotiated format and let WebRTC request that frame on loss.
class PreferredDecoder final : public webrtc::VideoDecoder {
 public:
  PreferredDecoder(DecodeCodec codec,
                   std::unique_ptr<webrtc::VideoDecoder> software,
                   uint32_t lose_after)
      : codec_(codec),
        software_(std::move(software)),
        lose_after_(lose_after) {}
  bool Configure(const Settings& settings) override {
    auto* callback = callback_.get();
    Release();
    callback_ = callback;
    settings_ = settings;
    hardware_ = std::make_unique<Decoder>(codec_, true);
    if (hardware_->Configure(settings)) {
      return !callback_ || hardware_->RegisterDecodeCompleteCallback(
                               callback_) == WEBRTC_VIDEO_CODEC_OK;
    }
    return SwitchToSoftware("unavailable");
  }
  int32_t RegisterDecodeCompleteCallback(
      webrtc::DecodedImageCallback* callback) override {
    callback_ = callback;
    return Active()->RegisterDecodeCompleteCallback(callback);
  }
  DecoderInfo GetDecoderInfo() const override {
    return Active()->GetDecoderInfo();
  }
  int32_t Decode(const webrtc::EncodedImage& image,
                 int64_t render_time) override {
    const bool hardware = hardware_ != nullptr;
    bool silent = false;
    auto result = DecodeFrame(image, render_time, &silent);
    if (!image.PacketInfos().empty()) {
      VideoMeasurements::Get().Decode(image.PacketInfos().front().ssrc(),
          result < 0, silent, hardware && !hardware_);
    }
    return result;
  }
  int32_t DecodeFrame(const webrtc::EncodedImage& image, int64_t render_time,
                      bool* silent) {
    if (hardware_) {
      // Tests invalidate this stream's own MFT after verified hardware output.
      if (lose_after_ && hardware_->frames() == lose_after_) {
        hardware_->Release();
      }
      const uint64_t before = hardware_->frames();
      int32_t rv = hardware_->Decode(image, render_time);
      const bool emitted = hardware_->frames() != before;
      *silent = !emitted;
      if (emitted) {
        silent_inputs_ = 0;
      }
      // Allow a short pipeline delay on interframes.
      const bool key =
          image.FrameType() == webrtc::VideoFrameType::kVideoFrameKey;
      // A static desktop may send just one keyframe. Recover immediately if
      // the hardware accepts it without producing a picture.
      if (rv >= 0 && (emitted || (!key && ++silent_inputs_ <= 8))) {
        return rv;
      }
      if (!SwitchToSoftware(rv < 0 ? "decode-error" : "no-output")) {
        return WEBRTC_VIDEO_CODEC_ERROR;
      }
      if (emitted) {
        return WEBRTC_VIDEO_CODEC_OK_REQUEST_KEYFRAME;
      }
    }
    if (!sw_configured_ ||
        (need_key_ &&
         image.FrameType() != webrtc::VideoFrameType::kVideoFrameKey)) {
      return WEBRTC_VIDEO_CODEC_ERROR;
    }
    int32_t rv = software_->Decode(image, render_time);
    *silent |= rv == WEBRTC_VIDEO_CODEC_NO_OUTPUT;
    need_key_ = rv < 0;
    return rv;
  }
  int32_t Release() override {
    if (hardware_) {
      hardware_->Release();
    }
    hardware_.reset();
    if (sw_configured_) {
      software_->Release();
    }
    sw_configured_ = false;
    silent_inputs_ = 0;
    callback_ = nullptr;
    return WEBRTC_VIDEO_CODEC_OK;
  }

 private:
  webrtc::VideoDecoder* Active() const {
    return hardware_ ? hardware_.get() : software_.get();
  }
  bool SwitchToSoftware(const char* reason) {
    hardware_->Release();
    hardware_.reset();
    Status(std::string("VIDEO_DECODER_FALLBACK codec=") +
           (DecodeCodecName(codec_)) + " reason=" + reason + " backend=" +
           (codec_ == DecodeCodec::kVp9   ? "libvpx"
            : codec_ == DecodeCodec::kAv1 ? "dav1d"
                                          : "MediaFoundation-software"));
    need_key_ = true;
    sw_configured_ = software_->Configure(settings_);
    return sw_configured_ &&
           (!callback_ || software_->RegisterDecodeCompleteCallback(
                              callback_) == WEBRTC_VIDEO_CODEC_OK);
  }
  const DecodeCodec codec_;
  std::unique_ptr<webrtc::VideoDecoder> software_;
  const uint32_t lose_after_;
  unsigned silent_inputs_ = 0;
  std::unique_ptr<Decoder> hardware_;
  Settings settings_;
  raw_ptr<webrtc::DecodedImageCallback> callback_ = nullptr;
  bool sw_configured_ = false;
  bool need_key_ = true;
};

class Factory final : public webrtc::VideoDecoderFactory {
 public:
  Factory(std::unique_ptr<webrtc::VideoDecoderFactory> fallback,
          bool h264_only,
          H264DecodeSupport h264_support,
          uint32_t lose_after)
      : fallback_(std::move(fallback)),
        h264_only_(h264_only),
        h264_support_(h264_support),
        lose_after_(lose_after) {}
  std::vector<webrtc::SdpVideoFormat> GetSupportedFormats() const override {
    return DesktopDecoderFormats(fallback_->GetSupportedFormats(),
                                 h264_support_, h264_only_);
  }
  std::unique_ptr<webrtc::VideoDecoder> Create(
      const webrtc::Environment& env,
      const webrtc::SdpVideoFormat& format) override {
    if (format.IsSameCodec(DesktopH264Format())) {
      if (h264_support_ == H264DecodeSupport::kUnavailable) {
        return nullptr;
      }
      return std::make_unique<PreferredDecoder>(
          DecodeCodec::kH264,
          std::make_unique<Decoder>(DecodeCodec::kH264, false), lose_after_);
    }
    if (h264_only_) {
      return nullptr;
    }
    auto software = fallback_->Create(env, format);
    if (software && format.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0())) {
      return std::make_unique<PreferredDecoder>(
          DecodeCodec::kAv1, std::move(software), lose_after_);
    }
    if (software && format.IsSameCodec(webrtc::SdpVideoFormat::VP9Profile0())) {
      return std::make_unique<PreferredDecoder>(
          DecodeCodec::kVp9,
          SoftwareFallbackDecoder(DecodeCodec::kVp9, std::move(software)),
          lose_after_);
    }
    return software;
  }

 private:
  std::unique_ptr<webrtc::VideoDecoderFactory> fallback_;
  const bool h264_only_;
  const H264DecodeSupport h264_support_;
  const uint32_t lose_after_;
};
}  // namespace

std::unique_ptr<webrtc::VideoDecoderFactory> WithWindowsVideoDecoders(
    std::unique_ptr<webrtc::VideoDecoderFactory> fallback,
    uint32_t lose_after_frames_for_testing) {
  // This short capability probe also runs on launcher/test threads which
  // may already belong to an STA. It retains no COM interfaces.
  APTTYPE apartment;
  APTTYPEQUALIFIER qualifier;
  std::optional<base::win::ScopedCOMInitializer> com;
  if (CoGetApartmentType(&apartment, &qualifier) == CO_E_NOTINITIALIZED) {
    com.emplace(base::win::ScopedCOMInitializer::kMTA);
  }
  const bool h264_only =
      base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "viewer-video-codec") == "h264";
  auto support = H264DecodeSupport::kUnavailable;
  if ((!com || com->Succeeded()) && NewDecoder(DecodeCodec::kH264, nullptr)) {
    DecodeSurface surface;
    support = NewDecoder(DecodeCodec::kH264, &surface)
                  ? H264DecodeSupport::kHardware
                  : H264DecodeSupport::kSoftware;
  }
  if (h264_only) {
    Status(support == H264DecodeSupport::kUnavailable
               ? "VIDEO_DECODER_FORMATS NONE"
               : "VIDEO_DECODER_FORMATS H264_ONLY");
  }
  return std::make_unique<Factory>(std::move(fallback), h264_only, support,
                                   lose_after_frames_for_testing);
}
}  // namespace remote_desktop
