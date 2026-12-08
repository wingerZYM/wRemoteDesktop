"""Generate Host-local copies of the remoting GPU encoder for AV1 and H.264."""
from pathlib import Path
import sys

def change(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Review upstream Windows encoder integration at {old!r}")
    return text.replace(old, new)

gpu, dest = map(Path, sys.argv[1:])
dest.mkdir(parents=True, exist_ok=True)
text = gpu.read_text()
text = change(text, 'std::make_unique<base::win::ScopedCOMInitializer>();',
              'std::make_unique<base::win::ScopedCOMInitializer>(base::win::ScopedCOMInitializer::kMTA);')
text = change(text, 'static_cast<uint32_t>(kTargetFrameRate * 1024 * 1024 * 8)',
              'static_cast<uint32_t>(std::clamp(bitrate_filter_.GetTargetBitrateKbps(), 1, 100000)) * 1000')
text = change(text, '    BeginInitialization();',
              '''    if (params.bitrate_kbps > 0)
      bitrate_filter_.SetBandwidthEstimateKbps(params.bitrate_kbps);
    BeginInitialization();''')
text = change(text, '  encoded_frame->dimensions = {input_coded_size_.width(),\n                               input_coded_size_.height()};',
              '  encoded_frame->dimensions = {input_visible_size_.width(), input_visible_size_.height()};')
# The MFT consumes its first NeedInput credit after RequireBitstreamBuffers
# returns. Submitting from that callback can leave the only frame queued.
text = change(text, '  state_ = INITIALIZED;\n  RunAnyPendingEncode();',
              '  state_ = INITIALIZED;\n'
              '  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(FROM_HERE,\n'
              '      base::BindOnce(&Core::RunAnyPendingEncode, weak_factory_.GetWeakPtr()));')
text = change(text, '  THREAD_CHECKER(thread_checker_);', '  THREAD_CHECKER(thread_checker_);\n  base::WeakPtrFactory<Core> weak_factory_{this};')
text = change(text, '#include "base/memory/ptr_util.h"', '#include "base/memory/ptr_util.h"\n#include "base/memory/weak_ptr.h"')
# Replace the H.264-only public factory with gpu_factory.cc. Keep Core's
# device setup and data path shared by both negotiated formats.
factory_start = "// static\nstd::unique_ptr<WebrtcVideoEncoder> WebrtcVideoEncoderGpu::CreateForH264()"
if text.count(factory_start) != 1 or text.count("::IsSupportedByH264(") != 1:
    raise ValueError("Review upstream GPU encoder factory")
text = text.split(factory_start)[0] + "}  // namespace remoting\n"
text = change(text, '"remoting/codec/webrtc_video_encoder_gpu.h"',
              '"remote_desktop/host/win/h264/gpu_encoder.h"')
text = text.replace("WebrtcVideoEncoderGpu", "WindowsDesktopGpuEncoder")
text = change(text, "constexpr VideoCodecProfile kH264Profile = VideoCodecProfile::H264PROFILE_MAIN;", "")
text = change(text, "encoded_frame->codec = webrtc::kVideoCodecH264;",
              """encoded_frame->codec = codec_profile_ == media::AV1PROFILE_PROFILE_MAIN
                             ? webrtc::kVideoCodecAV1 : webrtc::kVideoCodecH264;""")
text = change(text, "encoded_frame->profile = static_cast<int>(codec_profile_);",
              """encoded_frame->profile = codec_profile_ == media::AV1PROFILE_PROFILE_MAIN
                               ? 0 : static_cast<int>(codec_profile_);""")
# The VEA can signal a terminal failure without returning a bitstream. Finish
# the in-flight request on that signal so the wrapper retries the same frame.
text = change(text, '#include "base/logging.h"',
              '#include "base/logging.h"\n#include "remote_desktop/shared/runtime.h"')
text = change(text, '  State state_ = UNINITIALIZED;',
              '  State state_ = UNINITIALIZED;\n  bool accelerator_failed_ = false;')
text = change(text, '  if (state_ == INITIALIZATION_ERROR) {', """  if (accelerator_failed_) {
    std::move(done).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
    return;
  }
  if (state_ == INITIALIZATION_ERROR) {""")
text = change(text, '  CHECK(state_ == INITIALIZING);', """  if (accelerator_failed_)
    return;
  if (state_ != INITIALIZING || !output_buffer_size) {
    NotifyErrorStatus({media::EncoderStatus::Codes::kInvalidOutputBuffer,
                       "Invalid encoder buffer request"});
    return;
  }""")
text = change(text, '    // TODO(gusss): Do we need to handle mapping failure more gracefully?\n'
              '    CHECK(output_buffer->IsValid());', """    if (!output_buffer->IsValid()) {
      NotifyErrorStatus({media::EncoderStatus::Codes::kInvalidOutputBuffer,
                         "Could not allocate encoder output buffer"});
      return;
    }""")
text = change(text, '    UseOutputBitstreamBufferId(i);',
              '    UseOutputBitstreamBufferId(i);\n    if (accelerator_failed_) return;')
text = change(text, '  video_encode_accelerator_->Encode(video_frame, params.key_frame);',
              '  if (!accelerator_failed_)\n    video_encode_accelerator_->Encode(video_frame, params.key_frame);')
# Validate driver metadata before indexing shared memory or completing a
# request. Move the callback out first: recycling a buffer may re-enter VEA.
text = change(text, '  auto encoded_frame = std::make_unique<EncodedFrame>();', """  if (accelerator_failed_)
    return;
  if (bitstream_buffer_id < 0 ||
      static_cast<size_t>(bitstream_buffer_id) >= output_buffers_.size()) {
    NotifyErrorStatus({media::EncoderStatus::Codes::kInvalidOutputBuffer,
                       "Invalid encoder output buffer ID"});
    return;
  }
  auto it = callbacks_.find(metadata.timestamp);
  if (it == callbacks_.end() || !metadata.end_of_picture()) {
    NotifyErrorStatus({media::EncoderStatus::Codes::kEncoderFailedEncode,
                       "Unmatched or incomplete encoder output"});
    return;
  }
  if (metadata.dropped_frame()) {
    auto done = std::move(it->second);
    callbacks_.erase(it);
    std::move(done).Run(EncodeResult::SUCCEEDED, nullptr);
    UseOutputBitstreamBufferId(bitstream_buffer_id);
    return;
  }
  auto encoded_frame = std::make_unique<EncodedFrame>();""")
text = change(text, '  CHECK(output_buffer->IsValid());', """  if (!output_buffer || !output_buffer->IsValid() ||
      !metadata.payload_size_bytes ||
      metadata.payload_size_bytes > output_buffer->mapping.size()) {
    NotifyErrorStatus({media::EncoderStatus::Codes::kInvalidOutputBuffer,
                       "Invalid encoder output payload"});
    return;
  }""")
text = change(text, """  UseOutputBitstreamBufferId(bitstream_buffer_id);

  auto callback_it = callbacks_.find(metadata.timestamp);
  CHECK(callback_it != callbacks_.end())
      << "Callback not found for timestamp " << metadata.timestamp;
  std::move(std::get<1>(*callback_it))
      .Run(EncodeResult::SUCCEEDED, std::move(encoded_frame));
  callbacks_.erase(metadata.timestamp);""", """  auto done = std::move(it->second);
  callbacks_.erase(it);
  std::move(done).Run(EncodeResult::SUCCEEDED, std::move(encoded_frame));
  UseOutputBitstreamBufferId(bitstream_buffer_id);""")
text = change(text, '  LOG(ERROR) << "NotifyErrorStatus() is called, code="\n'
              '             << static_cast<int32_t>(status.code())\n'
              '             << ", message=" << status.message();', """  if (accelerator_failed_) return;
  accelerator_failed_ = true;
  const char* codec = codec_profile_ == media::AV1PROFILE_PROFILE_MAIN ? "AV1" : "H264";
  remote_desktop::Status(std::string("VIDEO_ENCODER_ERROR codec=") + codec +
      " code=" + std::to_string(static_cast<int>(status.code())) +
      " detail=" + std::string(status.message()));
  for (auto& entry : callbacks_) {
    std::move(entry.second).Run(EncodeResult::UNKNOWN_ERROR, nullptr);
  }
  callbacks_.clear();
  RunAnyPendingEncode();""")

(dest / 'gpu.cc').write_text(text)
