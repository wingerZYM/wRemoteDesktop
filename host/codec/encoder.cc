#include "remote_desktop/host/codec/encoder.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/environment.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "base/types/expected.h"
#include "build/build_config.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/shared/vp9.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "third_party/openh264/src/codec/api/wels/codec_api.h"
#include "third_party/webrtc/api/video/i420_buffer.h"
#include "third_party/webrtc/api/video_codecs/video_codec.h"
#include "third_party/webrtc/modules/desktop_capture/shared_desktop_frame.h"

namespace remote_desktop {
namespace {
using Encoder = remoting::WebrtcVideoEncoder;

struct DeleteEncoder {
  void operator()(ISVCEncoder* encoder) const {
    encoder->Uninitialize();
    WelsDestroySVCEncoder(encoder);
  }
};

// Once H.264 is negotiated, a fallback must also emit H.264. Start the
// replacement stream with SPS/PPS and an IDR for the current desktop frame.
class OpenH264Encoder final : public Encoder {
 public:
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    auto packet = EncodeFrame(*frame, params);
    if (packet.has_value()) {
      std::move(done).Run(EncodeResult::SUCCEEDED, std::move(*packet));
    } else {
      std::move(done).Run(packet.error(), nullptr);
    }
  }

 private:
  base::expected<std::unique_ptr<EncodedFrame>, EncodeResult> EncodeFrame(
      const webrtc::DesktopFrame& frame,
      const FrameParams& params) {
    const int width = frame.size().width();
    const int height = frame.size().height();
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) {
      return base::unexpected(
          Encoder::EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY);
    }
    // H.264 4:2:0 represents dimensions in pairs of pixels.
    const int w = (width + 1) & ~1;
    const int h = (height + 1) & ~1;
    if (w * h > 8192 * 4320) {
      return base::unexpected(
          Encoder::EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY);
    }
    const int bitrate = std::clamp(params.bitrate_kbps, 1, 100000) * 1000;
    diagnostics::EncoderRequest(bitrate);
    if (!encoder_ || !size_.equals(frame.size())) {
      ISVCEncoder* raw = nullptr;
      if (WelsCreateSVCEncoder(&raw) != 0) {
        return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
      }
      std::unique_ptr<ISVCEncoder, DeleteEncoder> next(raw);
      SEncParamExt cfg{};
      if (next->GetDefaultParams(&cfg) != 0) {
        return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
      }
      cfg.iUsageType = SCREEN_CONTENT_REAL_TIME;
      cfg.iPicWidth = w;
      cfg.iPicHeight = h;
      cfg.fMaxFrameRate = std::clamp(params.fps, 1, 60);
      cfg.iTargetBitrate = bitrate;
      cfg.iRCMode = RC_BITRATE_MODE;
      cfg.bEnableFrameSkip = true;
      cfg.bEnableAdaptiveQuant = false;
      cfg.bEnableBackgroundDetection = false;
      cfg.iSpatialLayerNum = 1;
      cfg.iTemporalLayerNum = 1;
      cfg.iMultipleThreadIdc = Encoder::GetEncoderThreadCount(w);
      auto& layer = cfg.sSpatialLayers[0];
      layer.iVideoWidth = w;
      layer.iVideoHeight = h;
      layer.fFrameRate = cfg.fMaxFrameRate;
      layer.iSpatialBitrate = bitrate;
      layer.uiProfileIdc = PRO_MAIN;
      if (next->InitializeExt(&cfg) != 0) {
        return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
      }
      encoder_ = std::move(next);
      size_ = frame.size();
      bitrate_ = bitrate;
      buffer_ = webrtc::I420Buffer::Create(w, h);
      webrtc::I420Buffer::SetBlack(buffer_.get());
      force_key_ = true;
    }
    if (bitrate != bitrate_) {
      SBitrateInfo rate{SPATIAL_LAYER_ALL, bitrate};
      if (encoder_->SetOption(ENCODER_OPTION_BITRATE, &rate) == 0) {
        bitrate_ = bitrate;
      }
    }
    if (libyuv::ARGBToI420(
            frame.data(), frame.stride(), buffer_->MutableDataY(),
            buffer_->StrideY(), buffer_->MutableDataU(), buffer_->StrideU(),
            buffer_->MutableDataV(), buffer_->StrideV(), width, height)) {
      return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
    }
    SSourcePicture input{};
    input.iColorFormat = videoFormatI420;
    input.iPicWidth = w;
    input.iPicHeight = h;
    input.iStride[0] = buffer_->StrideY();
    input.iStride[1] = buffer_->StrideU();
    input.iStride[2] = buffer_->StrideV();
    input.pData[0] = buffer_->MutableDataY();
    input.pData[1] = buffer_->MutableDataU();
    input.pData[2] = buffer_->MutableDataV();
    timestamp_ += std::max(params.duration, base::Milliseconds(1));
    input.uiTimeStamp = timestamp_.InMilliseconds();
    if (force_key_ || params.key_frame) {
      encoder_->ForceIntraFrame(true);
    }
    SFrameBSInfo info{};
    if (encoder_->EncodeFrame(&input, &info) != 0) {
      return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
    }
    if (info.eFrameType == videoFrameTypeSkip) {
      return nullptr;
    }
    if (info.iFrameSizeInBytes <= 0) {
      return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
    }
    auto packet = std::make_unique<Encoder::EncodedFrame>();
    packet->data = webrtc::EncodedImageBuffer::Create(info.iFrameSizeInBytes);
    // SAFETY: the buffer owns exactly the number of bytes OpenH264 reports.
    auto remaining =
        UNSAFE_BUFFERS(base::span(packet->data->data(), packet->data->size()));
    auto layers = base::span(info.sLayerInfo);
    if (info.iLayerNum < 0 ||
        static_cast<size_t>(info.iLayerNum) > layers.size()) {
      return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
    }
    for (const auto& layer :
         layers.first(static_cast<size_t>(info.iLayerNum))) {
      if (layer.iNalCount <= 0 || !layer.pNalLengthInByte || !layer.pBsBuf) {
        return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
      }
      // SAFETY: OpenH264 returns iNalCount lengths and their contiguous
      // payload.
      const auto lengths = UNSAFE_BUFFERS(base::span(
          layer.pNalLengthInByte, static_cast<size_t>(layer.iNalCount)));
      size_t length = 0;
      for (int nal : lengths) {
        if (nal <= 0 || static_cast<size_t>(nal) > remaining.size() - length) {
          return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
        }
        length += static_cast<size_t>(nal);
      }
      remaining.take_first(length).copy_from(
          UNSAFE_BUFFERS(base::span(layer.pBsBuf, length)));
    }
    if (!remaining.empty()) {
      return base::unexpected(Encoder::EncodeResult::UNKNOWN_ERROR);
    }
    force_key_ = false;
    packet->codec = webrtc::kVideoCodecH264;
    packet->key_frame = info.eFrameType == videoFrameTypeIDR;
    packet->quantizer = 0;
    packet->dimensions = {w, h};
    return packet;
  }

 private:
  std::unique_ptr<ISVCEncoder, DeleteEncoder> encoder_;
  webrtc::scoped_refptr<webrtc::I420Buffer> buffer_;
  webrtc::DesktopSize size_;
  base::TimeDelta timestamp_;
  int bitrate_ = 0;
  bool force_key_ = true;
};

class PreferredEncoder final : public Encoder {
 public:
  PreferredEncoder(webrtc::VideoCodecType codec,
                   std::unique_ptr<Encoder> software,
                   std::unique_ptr<Encoder> hardware,
                   HardwareRetry retry = {},
                   std::shared_ptr<H264Refresh> refresh = nullptr)
      : codec_(codec),
        software_(std::move(software)),
        gpu_(std::move(hardware)),
        retry_(std::move(retry)),
        refresh_(std::move(refresh)) {}
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    if (!frame) {
      std::move(done).Run(EncodeResult::SUCCEEDED, nullptr);
      return;
    }
    FrameParams bounded = params;
    bounded.bitrate_kbps = BoundedEncoderKbps(params.bitrate_kbps);
    if (bounded.bitrate_kbps <= 0) {
      std::move(done).Run(EncodeResult::SUCCEEDED, nullptr);
      return;
    }
    encode_started_ = base::TimeTicks::Now();
    capture_ms_ = frame->capture_time_ms();
    if (!use_software_ && !gpu_) {
      ChooseHardware(frame->size(), params.fps);
      if (!gpu_) {
        SelectSoftware("unsupported-profile");
      }
    }
    if (use_software_) {
      EncodeSoftware(std::move(frame), bounded, std::move(done));
      return;
    }
    pending_ = webrtc::SharedDesktopFrame::Wrap(std::move(frame));
    params_ = bounded;
    if (key_drops_) {
      RequestKeyFrame(*pending_, params_);
    }
    done_ = std::move(done);
    SubmitHardware();
  }

 private:
  enum class Backend { kInjected, kVea, kNative };

  void ChooseHardware(webrtc::DesktopSize size, int fps) {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
    const auto mode = base::Environment::Create()->GetVar("WRD_HOST_ENCODER");
    if (mode == "native") {
      backend_ = Backend::kNative;
      gpu_ = CreateNativeHardwareEncoder(codec_);
      return;
    }
    if (mode != "vea")
      retry_ = base::BindOnce(&CreateNativeHardwareEncoder, codec_);
#endif
    backend_ = Backend::kVea;
    gpu_ = CreateVeaEncoder(codec_, size, fps, refresh_);
    if (!gpu_)
      TryCompatibilityEncoder("unsupported-profile");
  }

  bool TryCompatibilityEncoder(const char* reason) {
    if (!retry_)
      return false;
    Status(std::string("VIDEO_VEA_FALLBACK codec=") + CodecName() +
           " reason=" + reason);
    backend_ = Backend::kNative;
    gpu_ = std::move(retry_).Run();
    return !!gpu_;
  }

  void SubmitHardware() {
    auto timeout = base::Seconds(2);
#if BUILDFLAG(IS_LINUX)
    // GStreamer probes regular and low-power drivers sequentially.
    if (backend_ == Backend::kNative &&
        !pending_->size().equals(last_probe_size_)) {
      last_probe_size_ = pending_->size();
      timeout = base::Seconds(4);
    }
#endif
    watchdog_.Start(FROM_HERE, timeout,
                    base::BindOnce(&PreferredEncoder::FallBack,
                                   weak_.GetWeakPtr(), "timeout"));
    gpu_->Encode(
        pending_->Share(), params_,
        base::BindOnce(&PreferredEncoder::OnHardwareFrame, weak_.GetWeakPtr()));
  }

  const char* CodecName() const {
    return webrtc::CodecTypeToPayloadString(codec_);
  }
  void OnHardwareFrame(EncodeResult status,
                       std::unique_ptr<EncodedFrame> packet) {
    // A rate-control skip is not an encoder error. Retry an outstanding
    // IDR on a fresh capture, not the stale pixels that missed the budget.
    // Bound consecutive IDR skips so a stuck backend still fails over.
    if (status == EncodeResult::SUCCEEDED && !packet) {
      const bool needs_key = !reported_ || params_.key_frame ||
                             !encoded_size_.equals(pending_->size());
      if (!needs_key || (codec_ == webrtc::kVideoCodecH264 &&
                         ++key_drops_ <= 4)) {
        watchdog_.Stop();
        pending_.reset();
        std::move(done_).Run(status, nullptr);
        return;
      }
      FallBack("keyframe-dropped");
      return;
    }
    key_drops_ = 0;
    if (status != EncodeResult::SUCCEEDED || !packet || !packet->data ||
        !packet->data->size() || (!reported_ && !packet->key_frame)) {
      FallBack(status == EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY
                   ? "unsupported-profile"
                   : "encode-error");
      return;
    }
    if (codec_ == webrtc::kVideoCodecVP9) {
      // Keep driver-specific output (wrong profile, hidden frames, stale
      // references after a resize) out of the single-layer RTP packetizer.
      if (!vp9_parser_) {
        vp9_parser_ = std::make_unique<Vp9PictureParser>();
      }
      auto header =
          vp9_parser_->Parse(packet->data->data(), packet->data->size());
      const auto size = pending_->size();
      const bool needs_key =
          !reported_ || params_.key_frame || !encoded_size_.equals(size);
      if (!header || packet->codec != codec_ || packet->profile != 0 ||
          !packet->dimensions.equals(size) ||
          header->is_keyframe != packet->key_frame ||
          (needs_key && !packet->key_frame) ||
          header->frame_width != size.width() ||
          header->frame_height != size.height()) {
        FallBack("encode-error");
        return;
      }
    }
    watchdog_.Stop();
    pending_.reset();
    RecordFrame(*packet);
    if (backend_ == Backend::kNative)
      diagnostics::EncoderRequest(params_.bitrate_kbps * 1000);
    if (!reported_ && backend_ != Backend::kInjected) {
      Status(std::string("VIDEO_ENCODER_PATH codec=") + CodecName() +
             (backend_ == Backend::kVea ? " path=vea" : " path=native"));
    }
    ReportFrame("hardware");
    std::move(done_).Run(status, std::move(packet));
  }
  void RecordFrame(const EncodedFrame& packet) {
    // Compare within one stream. Two monitors can alternate different sizes.
    const bool changed = !reported_ || !encoded_size_.equals(packet.dimensions);
    encoded_size_ = packet.dimensions;
    diagnostics::EncodedFrame(packet.data->size(), encoded_size_.width(),
                              encoded_size_.height(), packet.key_frame, changed);
  }
  void ReportFrame(const char* backend) {
    diagnostics::VideoTiming(
        0, -1, capture_ms_,
        (base::TimeTicks::Now() - encode_started_).InMillisecondsF());
    if (!reported_) {
      Status(std::string("VIDEO_ENCODER codec=") + CodecName() +
             " backend=" + backend);
      reported_ = true;
    }
  }
  void SelectSoftware(const char* reason) {
    use_software_ = true;
    reported_ = false;
    Status(std::string("VIDEO_ENCODER_FALLBACK codec=") + CodecName() +
           " reason=" + reason);
  }
  void FallBack(const char* reason) {
    key_drops_ = 0;
    weak_.InvalidateWeakPtrs();
    watchdog_.Stop();
    gpu_.reset();
    params_.bitrate_kbps = BoundedEncoderKbps(params_.bitrate_kbps);
    if (TryCompatibilityEncoder(reason)) {
      // A late completion from the old encoder cannot finish the retry.
      reported_ = false;
      RequestKeyFrame(*pending_, params_);
      SubmitHardware();
      return;
    }
    SelectSoftware(reason);
    EncodeSoftware(std::move(pending_), params_, std::move(done_));
  }
  static void RequestKeyFrame(webrtc::DesktopFrame& frame, FrameParams& params) {
    // A new decoder reference needs the whole desktop, even for a delta.
    frame.mutable_updated_region()->SetRect(
        webrtc::DesktopRect::MakeSize(frame.size()));
    params.key_frame = true;
    params.clear_active_map = true;
  }
  void EncodeSoftware(std::unique_ptr<webrtc::DesktopFrame> frame,
                      FrameParams params,
                      EncodeCallback done) {
    if (!reported_)
      RequestKeyFrame(*frame, params);
    // Bound the first burst from libaom, including an IDR-equivalent frame
    // after GPU fallback or a viewport resize. Delta frames retain the normal
    // quantizer range so static text can recover its detail.
    const auto size = frame->size();
    if (codec_ == webrtc::kVideoCodecAV1 && params.bitrate_kbps > 0 &&
        (params.key_frame || !size.equals(software_size_))) {
      const int64_t pixels = int64_t{size.width()} * size.height();
      const int64_t bps = int64_t{params.bitrate_kbps} * 1000;
      if (bps < 3 * pixels) {
        params.vpx_min_quantizer = bps < pixels ? 52 : 42;
        params.vpx_max_quantizer = 56;
      }
    }
    if (codec_ == webrtc::kVideoCodecVP9) {
      // The libvpx rate filter runs after this request, including on the
      // first software keyframe after a hardware failure.
      diagnostics::EncoderRequest(params.bitrate_kbps * 1000);
    }
    software_size_ = size;
    software_->Encode(std::move(frame), params,
                      base::BindOnce(&PreferredEncoder::OnSoftwareFrame,
                                     weak_.GetWeakPtr(), std::move(done)));
  }
  void OnSoftwareFrame(EncodeCallback done,
                       EncodeResult status,
                       std::unique_ptr<EncodedFrame> packet) {
    if (status == EncodeResult::SUCCEEDED && packet && packet->data &&
        packet->data->size()) {
      if (!reported_ && !packet->key_frame) {
        std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
        return;
      }
      RecordFrame(*packet);
      ReportFrame(codec_ == webrtc::kVideoCodecVP9   ? "libvpx"
                  : codec_ == webrtc::kVideoCodecAV1 ? "libaom"
                                                     : "OpenH264");
    }
    std::move(done).Run(status, std::move(packet));
  }
  std::unique_ptr<Vp9PictureParser> vp9_parser_;
  webrtc::DesktopSize encoded_size_;
  webrtc::DesktopSize software_size_;
  const webrtc::VideoCodecType codec_;
  std::unique_ptr<Encoder> software_;
  std::unique_ptr<Encoder> gpu_;
  HardwareRetry retry_;
  const std::shared_ptr<H264Refresh> refresh_;
  std::unique_ptr<webrtc::SharedDesktopFrame> pending_;
  FrameParams params_;
  EncodeCallback done_;
  base::OneShotTimer watchdog_;
  base::TimeTicks encode_started_;
  int capture_ms_ = 0;
  Backend backend_ = Backend::kInjected;
  int key_drops_ = 0;
  bool use_software_ = false;
  bool reported_ = false;
#if BUILDFLAG(IS_LINUX)
  webrtc::DesktopSize last_probe_size_;
#endif
  base::WeakPtrFactory<PreferredEncoder> weak_{this};
};
}  // namespace

std::unique_ptr<Encoder> CreateDesktopH264Encoder(
    std::unique_ptr<Encoder> hardware,
    HardwareRetry retry,
    std::shared_ptr<H264Refresh> refresh) {
  return std::make_unique<PreferredEncoder>(
      webrtc::kVideoCodecH264, std::make_unique<OpenH264Encoder>(),
      std::move(hardware), std::move(retry), std::move(refresh));
}
std::unique_ptr<Encoder> CreateDesktopVp9Encoder(
    std::unique_ptr<Encoder> software,
    std::unique_ptr<Encoder> hardware) {
  return std::make_unique<PreferredEncoder>(
      webrtc::kVideoCodecVP9, std::move(software), std::move(hardware));
}

std::unique_ptr<Encoder> CreateDesktopAv1Encoder(
    std::unique_ptr<Encoder> software,
    std::unique_ptr<Encoder> hardware) {
  return std::make_unique<PreferredEncoder>(
      webrtc::kVideoCodecAV1, std::move(software), std::move(hardware));
}
}  // namespace remote_desktop
