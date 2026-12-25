// One VEA client for desktop capture. Chromium owns the hardware backends.
// Like remoting's WebrtcVideoEncoderGpu, use a dedicated sequence, CPU NV12
// input and one outstanding frame. The desktop wrapper serializes requests.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/feature_list.h"
#include "base/functional/bind.h"
#include "base/memory/unsafe_shared_memory_region.h"
#include "base/memory/weak_ptr.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/threading/sequence_bound.h"
#include "build/build_config.h"
#include "gpu/config/gpu_driver_bug_workarounds.h"
#include "gpu/config/gpu_info.h"
#include "gpu/config/gpu_preferences.h"
#include "media/base/bitstream_buffer.h"
#include "media/base/media_log.h"
#include "media/base/video_encoder.h"
#include "media/base/video_frame.h"
#include "media/gpu/gpu_video_encode_accelerator_factory.h"
#include "media/video/video_encode_accelerator.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/shared/adaptive_video.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/h264_observation.h"
#include "remote_desktop/shared/h264_send_budget.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/video_feedback.h"
#include "remote_desktop/shared/video_rate.h"
#include "third_party/libyuv/include/libyuv/convert_from_argb.h"
#include "third_party/webrtc/api/video_codecs/video_codec.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

#if BUILDFLAG(IS_WIN)
#include "base/win/scoped_com_initializer.h"
#include "media/base/win/mf_initializer.h"
#elif BUILDFLAG(IS_MAC)
#include "media/gpu/h264_ratectrl_rtc.h"
#elif defined(WRD_VEA_VAAPI)
#include "media/base/media_switches.h"
#include "media/gpu/vaapi/vaapi_wrapper.h"
#endif

namespace remote_desktop {
namespace {
using Encoder = remoting::WebrtcVideoEncoder;
using Result = Encoder::EncodeResult;
// Return the optional early-check ceiling with this exact input. A timed
// out worker must never update the wrapper for a later encoder.
using WorkerDone = base::OnceCallback<
    void(Result, std::unique_ptr<Encoder::EncodedFrame>, int)>;
using Vea = media::VideoEncodeAccelerator;
using Factory = media::GpuVideoEncodeAcceleratorFactory;

media::VideoCodecProfile Profile(webrtc::VideoCodecType codec) {
  if (codec == webrtc::kVideoCodecVP9) {
    return media::VP9PROFILE_PROFILE0;
  }
  return codec == webrtc::kVideoCodecAV1 ? media::AV1PROFILE_PROFILE_MAIN
                                         : media::H264PROFILE_MAIN;
}

bool Supports(webrtc::VideoCodecType codec,
              webrtc::DesktopSize size,
              int fps,
              bool* external = nullptr) {
#if defined(WRD_VEA_VAAPI)
  // A standalone Host has no Chrome GPU process to load libva for it.
  static const bool initialized = [] {
    media::VaapiWrapper::PreSandboxInitialization();
    return true;
  }();
  (void)initialized;
#endif
  for (const auto& p : Factory::GetSupportedProfiles(
           gpu::GpuPreferences(), gpu::GpuDriverBugWorkarounds(),
           gpu::GPUInfo::GPUDevice())) {
    if (p.profile == Profile(codec) && !p.is_software_codec &&
        p.min_resolution.width() <= size.width() &&
        size.width() <= p.max_resolution.width() &&
        p.min_resolution.height() <= size.height() &&
        size.height() <= p.max_resolution.height() &&
        p.max_framerate_denominator &&
        static_cast<uint64_t>(fps) * p.max_framerate_denominator <=
            p.max_framerate_numerator) {
      if (external) {
        *external = (p.rate_control_modes & Vea::kExternalMode) != 0;
      }
      return true;
    }
  }
  return false;
}

// Each resolution has its own client. Destroying it also invalidates pending
// buffer notifications from the previous accelerator.
class Session final : public Vea::Client {
 public:
  Session(webrtc::VideoCodecType codec,
          webrtc::DesktopSize size,
          bool controlled)
      : codec_(codec), size_(size), controlled_(controlled) {}

  webrtc::DesktopSize size() const { return size_; }
  bool controlled() const { return controlled_; }

  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              Encoder::FrameParams params,
              WorkerDone done,
              std::optional<H264RefinementBudget> budget) {
    if (failed_ || done_ || params.fps <= 0 || !params.duration.is_positive()) {
      std::move(done).Run(Result::UNKNOWN_ERROR, nullptr, 0);
      return;
    }
    budget_ = budget;
    frame_ = std::move(frame);
    params_ = params;
    done_ = std::move(done);
    if (vea_) {
      Submit();
      return;
    }
    params_.key_frame = true;
    // Probe on this worker so a slow POSIX driver is covered by the watchdog.
#if !BUILDFLAG(IS_WIN)
    bool external = false;
    if (!Supports(codec_, size_, params.fps, &external)) {
      Fail(Result::FRAME_SIZE_EXCEEDS_CAPABILITY);
      return;
    }
#if BUILDFLAG(IS_MAC)
    if (controlled_ && external) {
      controller_ = media::H264RateCtrlRTC::Create(RateConfig());
      if (controller_) {
        Status("VIDEO_H264_RATE mode=external");
      }
    }
#endif
#endif
    Vea::Config config(media::PIXEL_FORMAT_NV12, VisibleSize(), Profile(codec_),
                       Bitrate(), params.fps, Vea::Config::StorageType::kShmem,
                       Vea::Config::ContentType::kDisplay);
    config.required_encoder_type = Vea::Config::EncoderType::kHardware;
    config.require_low_delay = true;
    auto result = Factory::CreateVEA(config, this, gpu::GpuPreferences(),
                                     gpu::GpuDriverBugWorkarounds(),
                                     gpu::GPUInfo::GPUDevice());
    if (result.has_value()) {
      vea_ = std::move(result).value();
    }
    if (!vea_) {
      Fail(Result::UNKNOWN_ERROR);
    }
  }

  void RequireBitstreamBuffers(unsigned int,
                               const gfx::Size& coded_size,
                               size_t output_size) override {
    // VideoToolbox can call us before CreateVEA returns. Media Foundation
    // needs the callback to unwind before consuming its first input.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&Session::PrepareBuffers, weak_.GetWeakPtr(),
                                  coded_size, output_size));
  }

  void BitstreamBufferReady(
      int32_t id,
      const media::BitstreamBufferMetadata& metadata) override {
    if (failed_) {
      return;
    }
    if (!done_ || id != 0 || metadata.timestamp != timestamp_ ||
        !metadata.end_of_picture() || !mapping_.IsValid() ||
        metadata.payload_size_bytes > mapping_.size()) {
      Fail(Result::UNKNOWN_ERROR);
      return;
    }
    std::unique_ptr<Encoder::EncodedFrame> packet;
    if (!metadata.dropped_frame()) {
      if (!metadata.payload_size_bytes) {
        Fail(Result::UNKNOWN_ERROR);
        return;
      }
      auto bytes =
          mapping_.GetMemoryAsSpan<uint8_t>(metadata.payload_size_bytes);
      packet = std::make_unique<Encoder::EncodedFrame>();
      packet->data =
          webrtc::EncodedImageBuffer::Create(bytes.data(), bytes.size());
      packet->dimensions = size_;
      packet->key_frame = metadata.key_frame;
      packet->quantizer = 0;
#if BUILDFLAG(IS_MAC)
      if (controller_) {
        // Only externally controlled H.264 supplies a QP to the wrapper.
        packet->quantizer = submitted_qp_;
        rate_frame_.keyframe = metadata.key_frame;
        controller_->PostEncodeUpdate(metadata.payload_size_bytes, rate_frame_);
      }
#endif
      packet->codec = codec_;
      packet->profile = codec_ == webrtc::kVideoCodecH264 ? Profile(codec_) : 0;
    }
    // Recycling a buffer may reenter NotifyErrorStatus.
    std::move(done_).Run(Result::SUCCEEDED, std::move(packet), 0);
    ProvideBuffer();
  }

  void NotifyErrorStatus(const media::EncoderStatus& status) override {
    Status(std::string("VIDEO_ENCODER_ERROR codec=") +
           (webrtc::CodecTypeToPayloadString(codec_)) +
           " code=" + std::to_string(static_cast<int>(status.code())) +
           " detail=" + std::string(status.message()));
    Fail(Result::UNKNOWN_ERROR);
  }

 private:
  gfx::Size VisibleSize() const { return {size_.width(), size_.height()}; }

  media::Bitrate Bitrate() const {
#if BUILDFLAG(IS_MAC)
    if (controller_) {
      return media::Bitrate::ExternalRateControl();
    }
#endif
    return media::Bitrate::ConstantBitrate(params_.bitrate_kbps * 1000u);
  }

#if BUILDFLAG(IS_MAC)
  int HrdDivisor() const {
    // A 4K resize starts a new session. Budget a smaller first IDR so
    // the pacer isn't blocked behind it while scrolling. Keep half a
    // second of headroom for deltas, even after an oversized IDR.
    if (!params_.key_frame) {
      return 2;
    }
    return !rate_kbps_ && int64_t{size_.width()} * size_.height() >= 3840 * 2160
               ? 10
               : 3;
  }

  media::H264RateControlConfigRTC RateConfig() const {
    media::H264RateControlConfigRTC config;
    config.frame_size = VisibleSize();
    // Chromium 159's display predictor may reject every delta even after
    // the HRD has drained. Match 138's actual-byte drop policy for the
    // rate controller only. The VEA input remains desktop content.
    config.content_type = Vea::Config::ContentType::kCamera;
    config.gop_max_duration = base::TimeDelta::Max();
    config.num_temporal_layers = 1;
    config.frame_rate_max = params_.fps;
    auto& layer = config.layer_settings.emplace_back();
    layer.frame_rate = params_.fps;
    layer.avg_bitrate = params_.bitrate_kbps * 1000u;
    layer.peak_bitrate = layer.avg_bitrate * 3 / 2;
    layer.hrd_buffer_size = layer.avg_bitrate / 8 / HrdDivisor();
    layer.min_qp = 20;
    layer.max_qp = 51;
    return config;
  }
#endif

  void Fail(Result result) {
    failed_ = true;
    frame_.reset();
    if (done_) {
      std::move(done_).Run(result, nullptr, 0);
    }
  }

  void PrepareBuffers(gfx::Size coded_size, size_t output_size) {
    if (failed_) {
      return;
    }
    if (!vea_ || !frame_ || !output_size || region_.IsValid() ||
        coded_size.width() < size_.width() ||
        coded_size.height() < size_.height()) {
      Fail(Result::UNKNOWN_ERROR);
      return;
    }
    coded_size_ = coded_size;
    region_ = base::UnsafeSharedMemoryRegion::Create(output_size);
    if (region_.IsValid()) {
      mapping_ = region_.Map();
    }
    if (!mapping_.IsValid()) {
      Fail(Result::UNKNOWN_ERROR);
      return;
    }
    ProvideBuffer();
    if (!failed_) {
      Submit();
    }
  }

  void ProvideBuffer() {
    auto copy = region_.Duplicate();
    if (!copy.IsValid()) {
      Fail(Result::UNKNOWN_ERROR);
      return;
    }
    vea_->UseOutputBitstreamBuffer(
        media::BitstreamBuffer(0, std::move(copy), region_.GetSize()));
  }

  void Submit() {
    media::VideoEncoder::EncodeOptions options(params_.key_frame);
#if BUILDFLAG(IS_MAC)
    if (controller_) {
      if (!budget_ || params_.key_frame || !frame_->updated_region().is_empty()) {
        retry_.reset();
      }
      if (rate_kbps_ != params_.bitrate_kbps || rate_fps_ != params_.fps ||
          hrd_divisor_ != HrdDivisor()) {
        if (!controller_->UpdateRateControl(RateConfig())) {
          Fail(Result::UNKNOWN_ERROR);
          return;
        }
        hrd_divisor_ = HrdDivisor();
        rate_kbps_ = params_.bitrate_kbps;
        rate_fps_ = params_.fps;
      }
      // Debit actual compressed bytes and let elapsed time drain the HRD
      // even when WebRTC skipped input frames. Only skip before encoding.
      rate_frame_ = {params_.key_frame, 0, base::TimeTicks::Now() - origin_};
      if (controller_->ComputeQP(rate_frame_) ==
          media::H264RateCtrlRTC::FrameDropDecision::kDrop) {
        frame_.reset();
        std::move(done_).Run(Result::SUCCEEDED, nullptr, 0);
        return;
      }
      submitted_qp_ = controller_->GetQP();
      if (!params_.key_frame && frame_->updated_region().is_empty() &&
          (budget_ || allow_h264_refinement.load())) {
        // Only refine a static reference with an empty HRD. ComputeQP
        // above still owns all drops and PostEncodeUpdate debits actual
        // bytes, including any additional detail from this adjustment.
        int fullness[1] = {-1};
        controller_->GetBufferFullness(fullness, rate_frame_.timestamp);
        const bool replacement = budget_ && budget_->replacement;
        submitted_qp_ = StillDeltaQp(
            submitted_qp_, replacement ? 0 : fullness[0], params_.bitrate_kbps,
            int64_t{size_.width()} * size_.height());
        if (budget_) {
          int early_kbps = 0;
          auto qp = H264SendBudget::Get().SelectQp(
              *budget_, base::TimeTicks::Now().since_origin().InMilliseconds(),
              params_.bitrate_kbps, fullness[0], submitted_qp_,
              diagnostics::ReadEncodedTotals(), retry_, &early_kbps);
          if (!qp || !allow_h264_refinement.load() ||
              budget_->epoch != refinement_epoch.load()) {
            ++h264_budget_skipped;
            frame_.reset();
            std::move(done_).Run(Result::SUCCEEDED, nullptr, early_kbps);
            return;
          }
          if (*qp > submitted_qp_) {
            ++h264_budget_limited;
          }
          retry_.reset();
          submitted_qp_ = *qp;
        }
      }
      options.quantizer = submitted_qp_;
    }
#endif
    timestamp_ += params_.duration;
    auto input = media::VideoFrame::CreateFrame(
        media::PIXEL_FORMAT_NV12, coded_size_, gfx::Rect(VisibleSize()),
        VisibleSize(), timestamp_);
    using Plane = media::VideoFrame::Plane;
    if (!input ||
        libyuv::ARGBToNV12(
            frame_->data(), frame_->stride(), input->writable_data(Plane::kY),
            input->stride(Plane::kY), input->writable_data(Plane::kUV),
            input->stride(Plane::kUV), size_.width(), size_.height()) != 0) {
      Fail(Result::UNKNOWN_ERROR);
      return;
    }
    frame_.reset();
    vea_->RequestEncodingParametersChange(Bitrate(), params_.fps, std::nullopt);
    if (!failed_) {
      vea_->Encode(input, options);
    }
  }

  const webrtc::VideoCodecType codec_;
  const webrtc::DesktopSize size_;
  const bool controlled_;
#if BUILDFLAG(IS_MAC)
  const base::TimeTicks origin_ = base::TimeTicks::Now();
  std::unique_ptr<media::H264RateCtrlRTC> controller_;
  media::H264FrameParamsRTC rate_frame_{};
  int rate_kbps_ = 0;
  int rate_fps_ = 0;
  int hrd_divisor_ = 0;
  int submitted_qp_ = 0;
  std::shared_ptr<H264SendBudget::Retry> retry_;
#endif
  gfx::Size coded_size_;
  base::TimeDelta timestamp_;
  base::UnsafeSharedMemoryRegion region_;
  base::WritableSharedMemoryMapping mapping_;
  std::unique_ptr<webrtc::DesktopFrame> frame_;
  Encoder::FrameParams params_;
  std::optional<H264RefinementBudget> budget_;
  WorkerDone done_;
  bool failed_ = false;
  std::unique_ptr<Vea> vea_;
  base::WeakPtrFactory<Session> weak_{this};
};

class Worker {
 public:
  explicit Worker(webrtc::VideoCodecType codec) : codec_(codec) {}
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              Encoder::FrameParams params,
              WorkerDone done,
              std::optional<H264RefinementBudget> budget) {
    bool controlled = false;
#if BUILDFLAG(IS_MAC)
    const int fps = adaptive_video_fps.load();
    controlled = codec_ == webrtc::kVideoCodecH264 && fps > 0;
    if (controlled) {
      // Wrapper input spacing includes WebRTC drops. Feeding that back as
      // the desired cadence gives subsequent frames a still larger budget.
      params.fps = fps;
      params.duration = base::Hertz(fps);
    }
#endif
    if (!session_ || !session_->size().equals(frame->size()) ||
        session_->controlled() != controlled) {
      // A rate-control mode change replaces the encoder even if the
      // wrapper, dimensions and diagnostics generation did not change.
      if (session_ && codec_ == webrtc::kVideoCodecH264 &&
          H264Observation::Enabled()) {
        H264Observation::ResetPath();
      }
      session_.reset();
      session_ = std::make_unique<Session>(codec_, frame->size(), controlled);
    }
    session_->Encode(std::move(frame), params, std::move(done), budget);
  }

 private:
#if BUILDFLAG(IS_WIN)
  base::win::ScopedCOMInitializer com_{base::win::ScopedCOMInitializer::kMTA};
#endif
  const webrtc::VideoCodecType codec_;
  std::unique_ptr<Session> session_;
};

class DesktopVeaEncoder final : public Encoder {
 public:
  DesktopVeaEncoder(webrtc::VideoCodecType codec,
                    std::shared_ptr<H264Refresh> refresh)
      : refresh_(std::move(refresh)),
        worker_(base::ThreadPool::CreateSingleThreadTaskRunner(
                    {base::MayBlock(), base::WithBaseSyncPrimitives(),
                     base::TaskPriority::HIGHEST},
                    base::SingleThreadTaskRunnerThreadMode::DEDICATED),
                codec) {
#if BUILDFLAG(IS_MAC)
    h264_ = codec == webrtc::kVideoCodecH264;
#endif
  }

  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    if (!frame) {
      std::move(done).Run(Result::SUCCEEDED, nullptr);
      return;
    }
    if (!size_.equals(frame->size())) {
      size_ = frame->size();
      rate_ = {};
    }
    FrameParams request = params;
    int intervals = 1;
#if BUILDFLAG(IS_MAC)
    const int fps = adaptive_video_fps.load();
    if (h264_ && fps > 0) {
      const auto now = base::TimeTicks::Now();
      if (!params.key_frame && frame->updated_region().is_empty() &&
          allow_h264_refinement.load() && !last_input_.is_null()) {
        intervals = static_cast<int>(
            std::min(now - last_input_, base::Seconds(1)).InSecondsF() * fps);
      }
      last_input_ = now;
    }
#endif
    request.bitrate_kbps =
        rate_.Update(BoundedEncoderKbps(params.bitrate_kbps), intervals);
    if (!request.bitrate_kbps) {
      std::move(done).Run(Result::SUCCEEDED, nullptr);
      return;
    }
    auto completion =
        base::BindOnce(&DesktopVeaEncoder::Complete, weak_.GetWeakPtr(),
                       std::move(done), request.bitrate_kbps);
    // The wrapper serializes captures until this callback runs. Snapshot
    // here, before posting to the driver, which can outlive a timeout.
    worker_.AsyncCall(&Worker::Encode)
        .WithArgs(std::move(frame), request,
                  base::BindPostTaskToCurrentDefault(std::move(completion)),
                  refresh_ ? refresh_->candidate() : std::nullopt);
  }

 private:
  void Complete(EncodeCallback done,
                int request_kbps,
                Result result,
                std::unique_ptr<EncodedFrame> packet,
                int early_kbps) {
    if (early_kbps && refresh_) {
      refresh_->RequestEarlyCheck(early_kbps);
    }
    if (result == Result::SUCCEEDED && packet) {
      diagnostics::EncoderRequest(request_kbps * 1000);
    }
    std::move(done).Run(result, std::move(packet));
  }
  webrtc::DesktopSize size_;
#if BUILDFLAG(IS_MAC)
  bool h264_ = false;
  base::TimeTicks last_input_;
#endif
  EncoderRate rate_;
  const std::shared_ptr<H264Refresh> refresh_;
  base::SequenceBound<Worker> worker_;
  base::WeakPtrFactory<DesktopVeaEncoder> weak_{this};
};
}  // namespace

#if BUILDFLAG(IS_LINUX)
void InitializeLinuxVea() {
#if defined(WRD_VEA_VAAPI)
  if (!base::FeatureList::GetInstance()) {
    base::FeatureList::InitInstance(media::kAcceleratedVideoEncodeLinux.name,
                                    {});
  }
#endif
}
#endif

std::unique_ptr<Encoder> CreateVeaEncoder(
    webrtc::VideoCodecType codec,
    webrtc::DesktopSize size,
    int fps,
    std::shared_ptr<H264Refresh> refresh) {
  if ((codec != webrtc::kVideoCodecVP9 && codec != webrtc::kVideoCodecAV1 &&
       codec != webrtc::kVideoCodecH264) ||
      size.is_empty() || fps <= 0) {
    return nullptr;
  }
#if BUILDFLAG(IS_WIN)
  // Windows callers also use this factory to query driver availability.
  base::win::ScopedCOMInitializer com(base::win::ScopedCOMInitializer::kMTA);
  if (!media::InitializeMediaFoundation() || !Supports(codec, size, fps)) {
    return nullptr;
  }
#elif BUILDFLAG(IS_LINUX) && !defined(WRD_VEA_VAAPI)
  return nullptr;
#endif
  return std::make_unique<DesktopVeaEncoder>(codec, std::move(refresh));
}
}  // namespace remote_desktop
