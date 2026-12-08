#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <string>

#include "base/apple/foundation_util.h"
#include "base/apple/scoped_cftyperef.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "media/base/mac/videotoolbox_helpers.h"
#include "remote_desktop/host/codec/encoder.h"
#include "remote_desktop/shared/runtime.h"
#include "third_party/dav1d/libdav1d/include/dav1d/dav1d.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

namespace remote_desktop {
namespace {
using Encoder = remoting::WebrtcVideoEncoder;
using base::apple::ScopedCFTypeRef;

// AV1 in an ISOBMFF sample uses low-overhead OBUs. The sequence header may
// live in av1C instead of in the keyframe; an RTP receiver needs it in-band.
bool CopyAv1(CMSampleBufferRef sample, bool key, std::string& bytes) {
  auto block = CMSampleBufferGetDataBuffer(sample);
  const size_t length = block ? CMBlockBufferGetDataLength(block) : 0;
  if (!length || length > 32 * 1024 * 1024) {
    return false;
  }
  bytes.resize(length);
  if (CMBlockBufferCopyDataBytes(block, 0, length, bytes.data()) != noErr) {
    return false;
  }
  if (!key) {
    return true;
  }
  Dav1dSequenceHeader header{};
  auto parse = [&] {
    return dav1d_parse_sequence_header(
               &header, reinterpret_cast<const uint8_t*>(bytes.data()),
               bytes.size()) == 0;
  };
  if (!parse()) {
    auto description = CMSampleBufferGetFormatDescription(sample);
    NSDictionary* atoms =
        (__bridge NSDictionary*)CMFormatDescriptionGetExtension(
            description,
            kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    NSData* config = atoms[@"av1C"];
    if (![config isKindOfClass:[NSData class]] || config.length <= 4 ||
        config.length > 65536) {
      return false;
    }
    auto record = base::apple::NSDataToSpan(config);
    if (record.front() != 0x81) {
      return false;
    }
    auto obu = record.subspan(4u);
    bytes.insert(0, reinterpret_cast<const char*>(obu.data()), obu.size());
    if (!parse()) {
      return false;
    }
  }
  return header.profile == 0 && header.hbd == 0 &&
         header.layout == DAV1D_PIXEL_LAYOUT_I420;
}

class VTEncoder final : public Encoder {
 public:
  explicit VTEncoder(webrtc::VideoCodecType codec) : codec_(codec) {}

  bool OpenForFrame(webrtc::DesktopSize size, int fps) {
    NSMutableDictionary* spec = [NSMutableDictionary dictionary];
    spec[(__bridge id)
             kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder] =
        @YES;
    if (@available(macOS 12.0.1, *)) {
      if (codec_ == webrtc::kVideoCodecH264) {
        id low_latency = (__bridge id)
            kVTVideoEncoderSpecification_EnableLowLatencyRateControl;
        spec[low_latency] = @YES;
        if (Open(size, fps, spec)) {
          return true;
        }
        [spec removeObjectForKey:low_latency];
      }
    }
    return Open(size, fps, spec);
  }

  bool Open(webrtc::DesktopSize size, int fps, NSDictionary* spec) {
    if (size.is_empty() || size.width() > 8192 || size.height() > 8192 ||
        fps <= 0) {
      return false;
    }
    const auto type = codec_ == webrtc::kVideoCodecAV1 ? kCMVideoCodecType_AV1
                                                       : kCMVideoCodecType_H264;
    NSDictionary* pixels = @{
      (__bridge id)
      kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
      (__bridge id)kCVPixelBufferIOSurfacePropertiesKey : @{}
    };
    VTCompressionSessionRef raw = nullptr;
    OSStatus status = VTCompressionSessionCreate(
        nullptr, size.width(), size.height(), type,
        (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)pixels,
        nullptr, nullptr, nullptr, &raw);
    if (status != noErr) {
      Status(std::string("VIDEO_VT_CREATE codec=") +
             (codec_ == webrtc::kVideoCodecAV1 ? "AV1" : "H264") +
             " osstatus=" + std::to_string(status));
      return false;
    }
    media::video_toolbox::ScopedVTCompressionSessionRef candidate(raw);
    if (VTSessionSetProperty(raw, kVTCompressionPropertyKey_RealTime,
                             kCFBooleanTrue) != noErr ||
        VTSessionSetProperty(raw,
                             kVTCompressionPropertyKey_AllowFrameReordering,
                             kCFBooleanFalse) != noErr) {
      return false;
    }
    if (codec_ == webrtc::kVideoCodecH264 &&
        VTSessionSetProperty(raw, kVTCompressionPropertyKey_ProfileLevel,
                             kVTProfileLevel_H264_Main_AutoLevel) != noErr) {
      return false;
    }
    VTSessionSetProperty(raw, kVTCompressionPropertyKey_MaxFrameDelayCount,
                         (__bridge CFNumberRef) @0);
    VTSessionSetProperty(raw, kVTCompressionPropertyKey_ExpectedFrameRate,
                         (__bridge CFNumberRef) @(fps));
    if (VTCompressionSessionPrepareToEncodeFrames(raw) != noErr) {
      return false;
    }
    ScopedCFTypeRef<CFTypeRef> hardware;
    if (VTSessionCopyProperty(
            raw, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
            nullptr, hardware.InitializeInto()) != noErr ||
        !hardware || !CFEqual(hardware.get(), kCFBooleanTrue)) {
      return false;
    }
    session_ = std::move(candidate);
    size_ = size;
    bitrate_ = 0;
    return true;
  }

  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    const bool resized = !size_.equals(frame->size());
    if ((!session_ || resized) && !OpenForFrame(frame->size(), params.fps)) {
      std::move(done).Run(EncodeResult::FRAME_SIZE_EXCEEDS_CAPABILITY, nullptr);
      return;
    }
    const int bitrate = std::clamp(params.bitrate_kbps, 64, 100000) * 1000;
    if (bitrate_ != bitrate &&
        VTSessionSetProperty(session_.get(),
                             kVTCompressionPropertyKey_AverageBitRate,
                             (__bridge CFNumberRef) @(bitrate)) != noErr) {
      std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      return;
    }
    bitrate_ = bitrate;
    auto pool = VTCompressionSessionGetPixelBufferPool(session_.get());
    ScopedCFTypeRef<CVPixelBufferRef> pixel;
    if (!pool ||
        CVPixelBufferPoolCreatePixelBuffer(
            nullptr, pool, pixel.InitializeInto()) != kCVReturnSuccess ||
        CVPixelBufferGetPixelFormatType(pixel.get()) !=
            kCVPixelFormatType_32BGRA ||
        CVPixelBufferGetWidth(pixel.get()) !=
            static_cast<size_t>(size_.width()) ||
        CVPixelBufferGetHeight(pixel.get()) !=
            static_cast<size_t>(size_.height()) ||
        CVPixelBufferLockBaseAddress(pixel.get(), 0) != kCVReturnSuccess) {
      std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      return;
    }
    const size_t pitch = CVPixelBufferGetBytesPerRow(pixel.get());
    const size_t row_size = 4u * size_.width();
    auto* data =
        static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(pixel.get()));
    const size_t capacity = CVPixelBufferGetDataSize(pixel.get());
    if (!data || pitch < row_size ||
        capacity / pitch < static_cast<size_t>(size_.height())) {
      CVPixelBufferUnlockBaseAddress(pixel.get(), 0);
      std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      return;
    }
    // SAFETY: capacity and pitch bound each destination row. DesktopFrame
    // owns width BGRA pixels at each of the checked source row positions.
    auto destination = UNSAFE_BUFFERS(base::span(data, capacity));
    for (int y = 0; y < size_.height(); ++y) {
      destination.subspan(y * pitch, row_size)
          .copy_from(UNSAFE_BUFFERS(
              base::span(frame->GetFrameDataAtPos({0, y}), row_size)));
    }
    CVPixelBufferUnlockBaseAddress(pixel.get(), 0);
    NSDictionary* options =
        (params.key_frame || resized)
            ? @{(__bridge id)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES}
            : nil;
    auto runner = base::SequencedTaskRunner::GetCurrentDefault();
    auto weak = weak_.GetWeakPtr();
    const auto duration = std::max(params.duration, base::Microseconds(1));
    const auto pts = CMTimeMake(timestamp_.InMicroseconds(), 1000000);
    timestamp_ += duration;
    done_ = std::move(done);
    VTEncodeInfoFlags flags = 0;
    OSStatus status = VTCompressionSessionEncodeFrameWithOutputHandler(
        session_.get(), pixel.get(), pts,
        CMTimeMake(duration.InMicroseconds(), 1000000),
        (__bridge CFDictionaryRef)options, &flags,
        ^(OSStatus result, VTEncodeInfoFlags info, CMSampleBufferRef sample) {
          runner->PostTask(
              FROM_HERE,
              base::BindOnce(&VTEncoder::OnOutput, weak, result, info,
                             ScopedCFTypeRef<CMSampleBufferRef>(
                                 sample, base::scoped_policy::RETAIN)));
        });
    // Keep the prediction chain. Flushing a buffered session after each
    // input can make every frame an IDR. The shared watchdog takes over if
    // this device cannot deliver a frame independently in real time.
    if (status != noErr || (flags & kVTEncodeInfo_FrameDropped)) {
      std::move(done_).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
    }
  }

 private:
  void OnOutput(OSStatus status,
                VTEncodeInfoFlags flags,
                ScopedCFTypeRef<CMSampleBufferRef> sample) {
    if (!done_) {
      return;
    }
    auto packet = std::make_unique<EncodedFrame>();
    if (status != noErr || (flags & kVTEncodeInfo_FrameDropped) || !sample ||
        !CMSampleBufferDataIsReady(sample.get()) ||
        !CMSampleBufferGetFormatDescription(sample.get())) {
      std::move(done_).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      return;
    }
    NSArray* attachments =
        (__bridge NSArray*)CMSampleBufferGetSampleAttachmentsArray(sample.get(),
                                                                   false);
    const bool key =
        ![attachments.firstObject[(__bridge id)kCMSampleAttachmentKey_NotSync]
            boolValue];
    std::string bytes;
    bool ok = codec_ == webrtc::kVideoCodecAV1
                  ? CopyAv1(sample.get(), key, bytes)
                  : media::video_toolbox::CopySampleBufferToAnnexBBuffer(
                        media::VideoCodec::kH264, sample.get(), key, &bytes);
    if (!ok || bytes.empty()) {
      std::move(done_).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
      return;
    }
    packet->codec = codec_;
    packet->dimensions = size_;
    packet->key_frame = key;
    packet->quantizer = 0;
    packet->data = webrtc::EncodedImageBuffer::Create(
        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    std::move(done_).Run(EncodeResult::SUCCEEDED, std::move(packet));
  }
  const webrtc::VideoCodecType codec_;
  webrtc::DesktopSize size_;
  media::video_toolbox::ScopedVTCompressionSessionRef session_;
  base::TimeDelta timestamp_;
  EncodeCallback done_;
  int bitrate_ = 0;
  base::WeakPtrFactory<VTEncoder> weak_{this};
};

class AsyncVTEncoder final : public Encoder {
 public:
  explicit AsyncVTEncoder(std::unique_ptr<VTEncoder> encoder)
      : worker_(base::ThreadPool::CreateSequencedTaskRunner(
            {base::MayBlock(), base::TaskPriority::USER_VISIBLE})),
        encoder_(std::move(encoder)) {}

  ~AsyncVTEncoder() override {
    worker_->DeleteSoon(FROM_HERE, std::move(encoder_));
  }

  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override {
    // The deletion task runs on the same sequence after pending encode tasks.
    worker_->PostTask(
        FROM_HERE,
        base::BindOnce(&VTEncoder::Encode, base::Unretained(encoder_.get()),
                       std::move(frame), params,
                       base::BindPostTaskToCurrentDefault(std::move(done))));
  }

 private:
  scoped_refptr<base::SequencedTaskRunner> worker_;
  std::unique_ptr<VTEncoder> encoder_;
};
}  // namespace

std::unique_ptr<Encoder> CreatePlatformHardwareEncoder(
    webrtc::VideoCodecType codec,
    webrtc::DesktopSize /*size*/,
    int /*fps*/) {
  return std::make_unique<AsyncVTEncoder>(std::make_unique<VTEncoder>(codec));
}
}  // namespace remote_desktop
