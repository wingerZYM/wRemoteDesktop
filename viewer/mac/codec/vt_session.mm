#include "remote_desktop/viewer/mac/codec/vt_session.h"

#import <Foundation/Foundation.h>

#include <cmath>
#include <vector>

#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "media/base/video_color_space.h"
#include "media/gpu/mac/vt_config_util.h"
#include "remote_desktop/shared/vp9.h"
#include "third_party/dav1d/libdav1d/include/dav1d/dav1d.h"
#include "third_party/libgav1/src/src/obu_parser.h"
#include "third_party/libyuv/include/libyuv/convert.h"
#include "third_party/webrtc/common_video/h264/h264_common.h"

namespace remote_desktop {
namespace {
using base::apple::ScopedCFTypeRef;

ScopedCFTypeRef<CMVideoFormatDescriptionRef> Vp9Format(
    const webrtc::EncodedImage& image) {
  auto header = Vp9PictureParser().Parse(image.data(), image.size());
  if (!header || !header->is_keyframe) {
    return ScopedCFTypeRef<CMVideoFormatDescriptionRef>();
  }
  auto extensions = media::CreateFormatExtensions(
      kCMVideoCodecType_VP9, media::VP9PROFILE_PROFILE0, 8,
      media::VideoColorSpace::REC709(), std::nullopt, std::nullopt);
  ScopedCFTypeRef<CMVideoFormatDescriptionRef> format;
  CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCMVideoCodecType_VP9,
                                 header->frame_width, header->frame_height,
                                 extensions.get(), format.InitializeInto());
  return format;
}

bool ValidSize(size_t w, size_t h) {
  // Bound the pixel allocation before passing stream dimensions to WebRTC.
  return w && h && w <= 32768 && h <= 32768 && w * h <= 8192 * 4320;
}

// WebRTC supplies Annex B. VideoToolbox takes a length-prefixed access unit
// with its parameter sets in the format description.
bool H264Sample(const webrtc::EncodedImage& image,
                std::vector<uint8_t>& avcc,
                ScopedCFTypeRef<CMVideoFormatDescriptionRef>& format) {
  std::vector<const uint8_t*> sets;
  std::vector<size_t> sizes;
  for (const auto& n :
       webrtc::H264::FindNaluIndices({image.data(), image.size()})) {
    if (!n.payload_size || n.payload_size > UINT32_MAX) {
      return false;
    }
    // SAFETY: FindNaluIndices returns ranges within this access unit.
    const auto nal = UNSAFE_BUFFERS(base::span(image.data(), image.size()))
                         .subspan(n.payload_start_offset, n.payload_size);
    const auto type = webrtc::H264::ParseNaluType(nal.front());
    if (type == webrtc::H264::kSps || type == webrtc::H264::kPps) {
      sets.push_back(nal.data());
      sizes.push_back(nal.size());
      continue;
    }
    const uint32_t len = n.payload_size;
    for (int shift : {24, 16, 8, 0}) {
      avcc.push_back(static_cast<uint8_t>(len >> shift));
    }
    avcc.insert(avcc.end(), nal.begin(), nal.end());
  }
  if (!sets.empty() && CMVideoFormatDescriptionCreateFromH264ParameterSets(
                           kCFAllocatorDefault, sets.size(), sets.data(),
                           sizes.data(), 4, format.InitializeInto()) != noErr) {
    return false;
  }
  return !avcc.empty();
}

}  // namespace

webrtc::scoped_refptr<webrtc::I420Buffer> MacVTDecodeSession::CopyPixels(
    CVPixelBufferRef image) {
  const size_t coded_w = CVPixelBufferGetWidth(image);
  const size_t coded_h = CVPixelBufferGetHeight(image);
  const auto format = CVPixelBufferGetPixelFormatType(image);
  const bool full = format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
  if (!ValidSize(coded_w, coded_h) ||
      (!full && format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) ||
      CVPixelBufferGetPlaneCount(image) != 2) {
    return nullptr;
  }

  // Core Video measures the clean rectangle from the lower left. Copy only
  // whole visible pixels, using top-down offsets in the mapped NV12 planes.
  const CGRect clean = CVImageBufferGetCleanRect(image);
  const double left = std::ceil(CGRectGetMinX(clean));
  const double top = std::ceil(coded_h - CGRectGetMaxY(clean));
  const double right = std::floor(CGRectGetMaxX(clean));
  const double bottom = std::floor(coded_h - CGRectGetMinY(clean));
  if (!(left >= 0 && left < right && right <= coded_w && top >= 0 &&
        top < bottom && bottom <= coded_h)) {
    return nullptr;
  }
  const size_t x = left, y = top;
  const int w = right - left, h = bottom - top;
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(image, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(image, 1);
  if (CVPixelBufferGetWidthOfPlane(image, 0) < coded_w ||
      CVPixelBufferGetHeightOfPlane(image, 0) < coded_h ||
      CVPixelBufferGetWidthOfPlane(image, 1) < (coded_w + 1) / 2 ||
      CVPixelBufferGetHeightOfPlane(image, 1) < (coded_h + 1) / 2 ||
      y_stride < coded_w || uv_stride < 2 * ((coded_w + 1) / 2) ||
      y_stride > INT_MAX || uv_stride > INT_MAX ||
      CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) !=
          kCVReturnSuccess) {
    return nullptr;
  }
  const auto* luma =
      static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 0));
  const auto* uv =
      static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(image, 1));
  auto frame = webrtc::I420Buffer::Create(w, h);
  // SAFETY: The clean rectangle and both plane extents/strides were checked.
  int rv = !luma || !uv
               ? -1
               : libyuv::NV12ToI420(
                     UNSAFE_BUFFERS(luma + y * y_stride + x), y_stride,
                     UNSAFE_BUFFERS(uv + (y / 2) * uv_stride + (x / 2) * 2),
                     uv_stride, frame->MutableDataY(), frame->StrideY(),
                     frame->MutableDataU(), frame->StrideU(),
                     frame->MutableDataV(), frame->StrideV(), w, h);
  if (rv == 0 && full) {
    // The renderer consumes video-range I420. Normalize all three planes.
    rv = libyuv::J420ToI420(frame->DataY(), frame->StrideY(), frame->DataU(),
                            frame->StrideU(), frame->DataV(), frame->StrideV(),
                            frame->MutableDataY(), frame->StrideY(),
                            frame->MutableDataU(), frame->StrideU(),
                            frame->MutableDataV(), frame->StrideV(), w, h);
  }
  CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
  return rv == 0 ? frame : nullptr;
}

ScopedCFTypeRef<CMVideoFormatDescriptionRef> MacVTDecodeSession::Av1Format(
    const webrtc::EncodedImage& image) {
  // RTP keyframes carry the sequence OBU. Reconstruct the av1C atom from
  // those bytes even when the depacketizer supplies no out-of-band dimensions.
  Dav1dSequenceHeader header{};
  if (dav1d_parse_sequence_header(&header, image.data(), image.size()) ||
      !ValidSize(header.max_width, header.max_height)) {
    return ScopedCFTypeRef<CMVideoFormatDescriptionRef>();
  }
  size_t size = 0;
  auto av1c = libgav1::ObuParser::GetAV1CodecConfigurationBox(
      image.data(), image.size(), &size);
  if (!av1c) {
    return ScopedCFTypeRef<CMVideoFormatDescriptionRef>();
  }
  NSDictionary* extensions = @{
    (__bridge NSString*)
    kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms :
        @{@"av1C" : [NSData dataWithBytes:av1c.get() length:size]}
  };
  ScopedCFTypeRef<CMVideoFormatDescriptionRef> format;
  CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCMVideoCodecType_AV1,
                                 header.max_width, header.max_height,
                                 (__bridge CFDictionaryRef)extensions,
                                 format.InitializeInto());
  return format;
}

MacVTDecodeSession::MacVTDecodeSession(DecodeCodec codec, bool hardware)
    : codec_(codec), hardware_(hardware) {}

MacVTDecodeSession::~MacVTDecodeSession() {
  if (session_) {
    VTDecompressionSessionInvalidate(session_.get());
  }
}
bool MacVTDecodeSession::Supported() const {
  if (codec_ == DecodeCodec::kVp9) {
    static const bool supported = [] {
      VTRegisterSupplementalVideoDecoderIfAvailable(kCMVideoCodecType_VP9);
      return VTIsHardwareDecodeSupported(kCMVideoCodecType_VP9);
    }();
    return supported;
  }
  return VTIsHardwareDecodeSupported(codec_ == DecodeCodec::kAv1
                                         ? kCMVideoCodecType_AV1
                                         : kCMVideoCodecType_H264);
}
void MacVTDecodeSession::InvalidateForTesting() {
  if (session_) {
    VTDecompressionSessionInvalidate(session_.get());
  }
}
OSStatus MacVTDecodeSession::SetFormat(CMVideoFormatDescriptionRef format) {
  if (session_ && format_ && CFEqual(format_.get(), format)) {
    return noErr;
  }
  auto dims = CMVideoFormatDescriptionGetDimensions(format);
  if (!ValidSize(dims.width, dims.height)) {
    return kVTVideoDecoderBadDataErr;
  }
  NSDictionary* spec =
      hardware_
          ? @{
              (__bridge NSString*)
              kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder :
                  @YES
            }
          : @{
              (__bridge NSString*)
              kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder :
                  @NO
            };
  NSDictionary* pixels = @{
    (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @[
      @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
      @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
    ]
  };
  ScopedCFTypeRef<VTDecompressionSessionRef> candidate;
  OSStatus status = VTDecompressionSessionCreate(
      kCFAllocatorDefault, format, (__bridge CFDictionaryRef)spec,
      (__bridge CFDictionaryRef)pixels, nullptr, candidate.InitializeInto());
  if (status != noErr) {
    return status;
  }
  ScopedCFTypeRef<CFTypeRef> active;
  status = VTSessionCopyProperty(
      candidate.get(),
      kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
      kCFAllocatorDefault, active.InitializeInto());
  // Some software decoders omit this read-only property. The session
  // specification explicitly prohibits hardware in that case.
  const bool accelerated = active && CFEqual(active.get(), kCFBooleanTrue);
  if (hardware_ != accelerated || (hardware_ && status != noErr)) {
    VTDecompressionSessionInvalidate(candidate.get());
    return kVTVideoDecoderNotAvailableNowErr;
  }
  if (session_) {
    VTDecompressionSessionInvalidate(session_.get());
  }
  session_ = std::move(candidate);
  format_.reset(format, base::scoped_policy::RETAIN);
  return noErr;
}

webrtc::scoped_refptr<webrtc::I420Buffer> MacVTDecodeSession::Decode(
    const webrtc::EncodedImage& image,
    OSStatus& status) {
  status = kVTVideoDecoderBadDataErr;
  if (!image.size() || !image.data()) {
    return nullptr;
  }
  ScopedCFTypeRef<CMVideoFormatDescriptionRef> format;
  std::vector<uint8_t> avcc;
  const uint8_t* data = image.data();
  size_t size = image.size();
  if (codec_ != DecodeCodec::kH264) {
    if (image.FrameType() == webrtc::VideoFrameType::kVideoFrameKey) {
      format =
          codec_ == DecodeCodec::kVp9 ? Vp9Format(image) : Av1Format(image);
      if (!format) {
        return nullptr;
      }
    }
  } else {
    if (!H264Sample(image, avcc, format)) {
      return nullptr;
    }
    data = avcc.data();
    size = avcc.size();
  }
  if (format) {
    status = SetFormat(format.get());
    if (status != noErr) {
      return nullptr;
    }
  }
  if (!session_) {
    return nullptr;
  }
  ScopedCFTypeRef<CMBlockBufferRef> block;
  status = CMBlockBufferCreateWithMemoryBlock(
      kCFAllocatorDefault, nullptr, size, kCFAllocatorDefault, nullptr, 0, size,
      0, block.InitializeInto());
  if (status != noErr) {
    return nullptr;
  }
  status = CMBlockBufferReplaceDataBytes(data, block.get(), 0, size);
  if (status != noErr) {
    return nullptr;
  }
  ScopedCFTypeRef<CMSampleBufferRef> sample;
  status = CMSampleBufferCreateReady(kCFAllocatorDefault, block.get(),
                                     format_.get(), 1, 0, nullptr, 1, &size,
                                     sample.InitializeInto());
  if (status != noErr) {
    return nullptr;
  }
  // Both asynchronous and temporal processing are disabled. The callback
  // finishes before DecodeFrame returns and never outlives these locals.
  __block CVPixelBufferRef output = nullptr;
  __block OSStatus callback_status = kVTVideoDecoderBadDataErr;
  status = VTDecompressionSessionDecodeFrameWithOutputHandler(
      session_.get(), sample.get(), 0, nullptr,
      ^(OSStatus rv, VTDecodeInfoFlags flags, CVImageBufferRef pixels, CMTime,
        CMTime) {
        callback_status = rv;
        if (rv == noErr && pixels && !(flags & kVTDecodeInfo_FrameDropped)) {
          output = CVPixelBufferRetain(pixels);
        }
      });
  ScopedCFTypeRef<CVPixelBufferRef> decoded(output);
  if (status == noErr) {
    status = callback_status;
  }
  if (status != noErr || !decoded) {
    return nullptr;
  }
  auto frame = CopyPixels(decoded.get());
  if (!frame)
    status = kVTVideoDecoderBadDataErr;
  return frame;
}
}  // namespace remote_desktop
