#pragma once

#include "third_party/webrtc/api/video/encoded_image.h"

namespace remote_desktop {
// Prepare an Annex B keyframe for a VA decoder that retains reference frames
// in its output queue. Returns null when the original keyframe can be used.
webrtc::scoped_refptr<webrtc::EncodedImageBufferInterface>
PrepareVaH264Keyframe(const webrtc::EncodedImage& image);
}  // namespace remote_desktop
