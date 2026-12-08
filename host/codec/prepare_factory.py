"""Generate Host-local copies of the remoting codec factory and wrapper for AV1 and H.264."""
from pathlib import Path
import sys

def change(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Review upstream remoting codec factory at {old!r}")
    return text.replace(old, new)

factory, wrapper, dest = map(Path, sys.argv[1:])
dest.mkdir(parents=True, exist_ok=True)
text = factory.read_text()
start = text.index("  // This call will query")
end = text.index("#endif", start)
if 'supported_formats_.emplace_back("H264");' not in text[start:end]:
    raise ValueError("Review upstream format advertisement")
# OpenH264 is available even on hosts without a hardware H.264 encoder.
text = change(text, text[start:end], """  std::erase_if(supported_formats_, [](const auto& format) {
    return format.IsSameCodec(webrtc::SdpVideoFormat::AV1Profile0());
  });
  supported_formats_.insert(supported_formats_.begin(), {
      webrtc::SdpVideoFormat::AV1Profile0(),
      webrtc::SdpVideoFormat("H264", {{"packetization-mode", "1"},
          {"level-asymmetry-allowed", "1"}, {"profile-level-id", "4d0033"}})});
""")
(dest / 'factory.cc').write_text(text)

text = wrapper.read_text()
text = change(text, 'encoder_ = WebrtcVideoEncoderGpu::CreateForH264();',
              'encoder_ = remote_desktop::CreateDesktopH264Encoder();')
text = change(text, '#include "remoting/codec/webrtc_video_encoder_gpu.h"',
              '#include "remote_desktop/host/codec/encoder.h"')
# Profile 1 requires I444. The hardware path supplies NV12 (Profile 0).
text = change(text, 'encoder_->SetUseActiveMap(*active_map);\n      }',
              """encoder_->SetUseActiveMap(*active_map);
      }
      if (profile == webrtc::AV1Profile::kProfile0) {
        encoder_ = remote_desktop::CreateDesktopAv1Encoder(std::move(encoder_));
      }""")
text = change(text, '  if (encode_pending_) {\n    // If the encoder',
              '  if (encode_pending_ || codec_type_ == webrtc::kVideoCodecAV1 || '
              'codec_type_ == webrtc::kVideoCodecH264) {\n    // If the encoder')
(dest / 'wrapper.cc').write_text(text)
