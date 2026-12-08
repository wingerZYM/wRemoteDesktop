// Interface for the project-local adaptation of Chromium's remoting GPU
// encoder.
#pragma once

#include "base/memory/scoped_refptr.h"
#include "media/base/video_codecs.h"
#include "remoting/codec/webrtc_video_encoder.h"

namespace base {
class SingleThreadTaskRunner;
}

namespace remoting {
class WindowsDesktopGpuEncoder final : public WebrtcVideoEncoder {
 public:
  // Returns null when the driver exposes no compatible hardware profile.
  static std::unique_ptr<WebrtcVideoEncoder> CreateIfSupported(
      webrtc::VideoCodecType codec,
      webrtc::DesktopSize size,
      int fps);
  ~WindowsDesktopGpuEncoder() override;
  void Encode(std::unique_ptr<webrtc::DesktopFrame> frame,
              const FrameParams& params,
              EncodeCallback done) override;

 private:
  explicit WindowsDesktopGpuEncoder(media::VideoCodecProfile profile);
  class Core;
  std::unique_ptr<Core> core_;
  scoped_refptr<base::SingleThreadTaskRunner> hw_encode_task_runner_;
};
}  // namespace remoting
