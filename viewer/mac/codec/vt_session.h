#pragma once

#include <VideoToolbox/VideoToolbox.h>

#include "base/apple/scoped_cftyperef.h"
#include "remote_desktop/viewer/decoder_formats.h"
#include "third_party/webrtc/api/video/encoded_image.h"
#include "third_party/webrtc/api/video/i420_buffer.h"

namespace remote_desktop {
class MacVTDecodeSession {
 public:
  MacVTDecodeSession(DecodeCodec codec, bool hardware);
  ~MacVTDecodeSession();
  bool Supported() const;
  // Format description for an AV1 access unit as received from WebRTC RTP.
  static base::apple::ScopedCFTypeRef<CMVideoFormatDescriptionRef> Av1Format(
      const webrtc::EncodedImage& image);
  webrtc::scoped_refptr<webrtc::I420Buffer> Decode(
      const webrtc::EncodedImage& image,
      OSStatus& status);
  static webrtc::scoped_refptr<webrtc::I420Buffer> CopyPixels(
      CVPixelBufferRef image);
  void InvalidateForTesting();

 private:
  OSStatus SetFormat(CMVideoFormatDescriptionRef format);
  const DecodeCodec codec_;
  const bool hardware_;
  base::apple::ScopedCFTypeRef<CMVideoFormatDescriptionRef> format_;
  base::apple::ScopedCFTypeRef<VTDecompressionSessionRef> session_;
};
}  // namespace remote_desktop
