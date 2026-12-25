"""Generate Host-local copies of the remoting codec factory and wrapper for VP9, AV1 and H.264."""
from pathlib import Path
import sys

def change(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Review upstream remoting codec factory at {old!r}")
    return text.replace(old, new)

factory, wrapper, wrapper_header, av1_header, av1_source, dest = map(Path, sys.argv[1:])
dest.mkdir(parents=True, exist_ok=True)
def local_wrapper(source):
    return source.replace('WebrtcVideoEncoderWrapper', 'DesktopVideoEncoderWrapper').replace(
        '"remoting/protocol/webrtc_video_encoder_wrapper.h"',
        '"remote_desktop/host/codec/wrapper.h"')

header = local_wrapper(wrapper_header.read_text()).replace(
    'REMOTING_PROTOCOL_WEBRTC_VIDEO_ENCODER_WRAPPER_H_', 'WRD_CODEC_WRAPPER_H_')
header = change(header, '  bool top_off_active_',
                '  bool vp9_preferred_encoder_ = false;\n'
                '  int vp9_width_ = 0;\n  int vp9_height_ = 0;\n'
                '  remote_desktop::H264Observation h264_observation_;\n'
                '  remote_desktop::StillRefiner still_refiner_;\n'
                '  bool external_h264_ = false;\n  std::shared_ptr<remote_desktop::H264Refresh> refresh_;\n'
                '  bool last_unquantized_ = false;\n  bool top_off_active_')
(dest / 'wrapper.h').write_text('#include "remote_desktop/shared/adaptive_video.h"\n'
                                  '#include "remote_desktop/shared/h264_observation.h"\n' + header)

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
(dest / 'factory.cc').write_text(local_wrapper(text))

text = wrapper.read_text()
text = change(text, 'encoder_ = WebrtcVideoEncoderGpu::CreateForH264();',
              """refresh_ = std::make_shared<remote_desktop::H264Refresh>();
      encoder_ = remote_desktop::CreateDesktopH264Encoder(nullptr, {}, refresh_);""")
text = change(text, '#include "remoting/codec/webrtc_video_encoder_gpu.h"',
              '#include "remote_desktop/host/codec/encoder.h"')
vp9_setup = """      encoder_->SetLosslessColor(profile == webrtc::VP9Profile::kProfile1);
      if (speed.has_value()) {
        encoder_->SetEncoderSpeed(*speed);
      }"""
text = change(text, vp9_setup, vp9_setup + """
      if (profile == webrtc::VP9Profile::kProfile0) {
        vp9_preferred_encoder_ = true;
        encoder_ = remote_desktop::CreateDesktopVp9Encoder(std::move(encoder_));
      }""")
# Profile 1 requires I444. The hardware path supplies NV12 (Profile 0).
text = change(text, 'encoder_->SetUseActiveMap(*active_map);\n      }',
              """encoder_->SetUseActiveMap(*active_map);
      }
      if (profile == webrtc::AV1Profile::kProfile0) {
        encoder_ = remote_desktop::CreateDesktopAv1Encoder(std::move(encoder_));
      }""")
text = change(text, '  if (encode_pending_) {\n    // If the encoder',
              '  if (encode_pending_ || vp9_preferred_encoder_ || codec_type_ == webrtc::kVideoCodecAV1 || '
              'codec_type_ == webrtc::kVideoCodecH264) {\n    // If the encoder')
text = '#include "remote_desktop/shared/diagnostics.h"\n' + text
text = change(text, "  bitrate_kbps_ = parameters.bitrate.get_sum_kbps();",
              """  remote_desktop::diagnostics::WebrtcVideoRate(parameters.target_bitrate.get_sum_bps(),
                                                  parameters.bitrate.get_sum_bps());
  bitrate_kbps_ = parameters.bitrate.get_sum_kbps();""")
# Report the allocation handed to VP9 before the upstream VPX rate filter.
# Use the same per-session ceiling as the other encoders on a route change.
text = change(text, "  frame_params.bitrate_kbps = bitrate_kbps_;",
              """  frame_params.bitrate_kbps = bitrate_kbps_;
  if (codec_type_ == webrtc::kVideoCodecVP9) {
    frame_params.bitrate_kbps = remote_desktop::BoundedEncoderKbps(bitrate_kbps_);
    // The Profile 0 backend records its own (possibly smoothed) request.
    if (!vp9_preferred_encoder_)
      remote_desktop::diagnostics::EncoderRequest(frame_params.bitrate_kbps * 1000);
  }""")
# Chromium's software AV1 applies its own remoting bitrate floor after
# SetRates. Give only our private copy the same policy as the VEA client.
upstream = '"remoting/codec/webrtc_video_encoder_av1.h"'
local = '"remote_desktop/host/codec/desktop_av1.h"'
header = av1_header.read_text().replace("WEBRTC_VIDEO_ENCODER_AV1_H_",
                                        "WRD_DESKTOP_AV1_H_")
header = change(header, '#include "base/functional/callback.h"',
                '#include "base/functional/callback.h"\n'
                '#include "remote_desktop/shared/video_rate.h"')
header = change(header, '  EncoderBitrateFilter bitrate_filter_;',
                '  remote_desktop::EncoderRate rate_;')
impl = change(av1_source.read_text(), upstream,
              local + '\n#include "remote_desktop/shared/diagnostics.h"')
if 'kAv1MinimumTargetBitrateKbpsPerMegapixel' in impl:
    begin = impl.index('// Minimum target bitrate per megapixel.')
    end = impl.index('// Use the highest possible encoder speed', begin)
    impl = change(impl, impl[begin:end], '')
    init = 'kAv1MinimumTargetBitrateKbpsPerMegapixel'
else:
    init = '\n          EncoderBitrateFilter::kDefaultMinimumBitrateKbpsPerMegapixel'
impl = change(impl, ',\n      bitrate_filter_(' + init + ') {', ' {')
impl = change(impl, """  if (frame) {
    bitrate_filter_.SetFrameSize(frame->size().width(), frame->size().height());
  }
""", '')
impl = change(impl, '  if (!codec_ || !frame_size.equals(previous_frame_size)) {',
              '  if (!codec_ || !frame_size.equals(previous_frame_size)) {\n'
              '    rate_ = {};')
impl = change(impl, """  if (params.bitrate_kbps >= 0) {
    bitrate_filter_.SetBandwidthEstimateKbps(params.bitrate_kbps);
    if (config_.rc_target_bitrate !=
        static_cast<unsigned int>(bitrate_filter_.GetTargetBitrateKbps())) {
      config_.rc_target_bitrate = bitrate_filter_.GetTargetBitrateKbps();""",
              """  if (params.bitrate_kbps > 0) {
    const unsigned target = rate_.Update(params.bitrate_kbps);
    remote_desktop::diagnostics::EncoderRequest(target * 1000);
    if (config_.rc_target_bitrate != target) {
      config_.rc_target_bitrate = target;""")
for name, source in [('desktop_av1.h', header), ('desktop_av1.cc', impl)]:
    (dest / name).write_text(source.replace('WebrtcVideoEncoderAV1',
                                            'DesktopVideoEncoderAV1'))
text = change(text, upstream, local)
text = change(text, 'std::make_unique<WebrtcVideoEncoderAV1>()',
              'std::make_unique<DesktopVideoEncoderAV1>()')
# Feed an ordinary frame only when the native quantizer-driven loop is idle.
text = change(text, "  if (desktop_frame->updated_region().is_empty() && !top_off_active_ &&",
              """  const bool changed = !desktop_frame->updated_region().is_empty();
  ++remote_desktop::video_input_frames;
  if (changed)
    ++remote_desktop::video_motion_frames;
  const auto epoch = remote_desktop::refinement_epoch.load();
  const auto input_ms = encode_start.since_origin().InMilliseconds();
  const auto stop_request = codec_type_ == webrtc::kVideoCodecH264 && external_h264_
      ? remote_desktop::TakeStopKey(input_ms) : std::nullopt;
  if (stop_request) {
    pending_key_frame_request_ = true;
    remote_desktop::diagnostics::H264StopInput(*stop_request, input_ms);
  }
  const bool refresh = codec_type_ == webrtc::kVideoCodecH264 &&
      refresh_->Capture(input_ms, changed,
                       pending_key_frame_request_, remote_desktop::adaptive_video_fps.load() > 0,
                       external_h264_ && remote_desktop::allow_h264_refinement.load(), epoch, stop_request.has_value());
  if (codec_type_ == webrtc::kVideoCodecH264 &&
      remote_desktop::H264Observation::Enabled()) {
    h264_observation_.Input(input_ms, changed, pending_key_frame_request_,
        stop_request.has_value(), refresh_->replacement_input(),
        desktop_frame->size().width(), desktop_frame->size().height(),
        [&](int x, int y) {
          return *desktop_frame->GetFrameDataAtPos(webrtc::DesktopVector(x, y));
        }, refresh_->candidate().has_value());
  }
  const bool refine = still_refiner_.ShouldSend(
      input_ms, changed,
      last_unquantized_ && !pending_key_frame_request_ && !top_off_active_,
      remote_desktop::allow_refinement.load(), epoch);
  if (refine || (refresh && refresh_->refining()))
    ++remote_desktop::refined_frames;
  if (!changed && !refresh && !refine && !top_off_active_ &&""")
text = change(text, "  top_off_active_ = (frame->quantizer > kMinQuantizer);",
              """  external_h264_ = frame->codec == webrtc::kVideoCodecH264 && frame->quantizer > 0;
  // Profile 0 is counted by PreferredEncoder, including libvpx fallback.
  if (frame->codec == webrtc::kVideoCodecVP9 && !vp9_preferred_encoder_) {
    const int width = frame->dimensions.width();
    const int height = frame->dimensions.height();
    if (!vp9_width_)
      remote_desktop::Status("VIDEO_ENCODER codec=VP9 backend=libvpx");
    remote_desktop::diagnostics::EncodedFrame(
        frame->data->size(), width, height, frame->key_frame,
        vp9_width_ != width || vp9_height_ != height);
    vp9_width_ = width;
    vp9_height_ = height;
    // M138 moves the stats into the output frame. Newer versions clone them.
    const auto& stats = *frame->stats;
    remote_desktop::diagnostics::VideoTiming(
        0, -1,
        (stats.capture_ended_time - stats.capture_started_time).InMillisecondsF(),
        (stats.encode_ended_time - stats.encode_started_time).InMillisecondsF());
  }
  last_unquantized_ = frame->quantizer == 0 &&
      (codec_type_ == webrtc::kVideoCodecH264 || codec_type_ == webrtc::kVideoCodecAV1);
  top_off_active_ = !external_h264_ && (frame->quantizer > kMinQuantizer);""")
# H.264 with per-frame QP already budgets drops from actual encoded bytes.
# A second dropper can starve inter prediction when a 4K desktop scrolls.
text = change(text, "  return EncoderInfo();",
              """  EncoderInfo info;
  info.has_trusted_rate_controller = external_h264_;
  return info;""")
# A budget drop did not deliver the last changed pixels. Try the latest
# capture even if its update rectangle is empty, until one frame succeeds.
timestamped = "NotifyFrameDropped(uint32_t rtp_timestamp)" in text
if timestamped:
    # Only newer wrappers extrapolate from the last input on a timer.
    # Linux still gets periodic captures when the desktop is stationary.
    text = change(text, "    top_off_timer_.Start(FROM_HERE, top_off_interval, this,",
                  """#if BUILDFLAG(IS_LINUX)
    if (codec_type_ == webrtc::kVideoCodecAV1 &&
        remote_desktop::limit_av1_extrapolation.load())
      top_off_interval = std::max(top_off_interval, base::Milliseconds(250));
#endif
    top_off_timer_.Start(FROM_HERE, top_off_interval, this,""")
    text = change(text, "  EncodeDesktopFrame(last_capturer_fed_frame_->Share());",
                  """  ++remote_desktop::extrapolated_frames;
  EncodeDesktopFrame(last_capturer_fed_frame_->Share());""")
on_skip = ("UpdateTopOffExtrapolationTimer();" if timestamped
           else "NotifyFrameDropped();")
# The newer wrapper also needs the dropped input timestamp before encoding
# a queued frame replaces rtp_timestamp_.
notify = "      NotifyFrameDropped(rtp_timestamp_);\n" if timestamped else ""
text = change(text, f"""    top_off_active_ = false;
    {on_skip}
    DropPendingFrame();""",
              f"""    top_off_active_ = false;
    {on_skip}
    if (codec_type_ == webrtc::kVideoCodecH264) {{
{notify}      refresh_->Completed(false);
      SchedulePendingFrame();
    }} else {{
      DropPendingFrame();
    }}""")
# The next queued capture must see the send result for this input. A rejected
# H.264 frame cannot be used as a reference by the remote decoder.
start = text.index("  // If there was a successful capture while the encoder was working")
end = text.index("  // std::ref()", start)
assert text[start:end].count("SchedulePendingFrame();") == 1
assert text[start:end].count("ReturnEncodedFrame(*frame)") == 1
text = change(text, text[start:end], """  if (codec_type_ != webrtc::kVideoCodecH264)
    SchedulePendingFrame();
  webrtc::EncodedImageCallback::Result send_result = ReturnEncodedFrame(*frame);
  if (codec_type_ == webrtc::kVideoCodecH264) {
    const bool sent = send_result.error == webrtc::EncodedImageCallback::Result::OK;
    if (remote_desktop::H264Observation::Enabled()) {
      h264_observation_.Completed(sent, frame->key_frame, frame->quantizer,
          frame->data->size(), send_result.frame_id,
          remote_desktop::diagnostics::ReadEncodedTotals());
    }
    refresh_->Completed(sent, frame->data->size(), frame->quantizer,
                        frame->key_frame);
    if (!sent)
      pending_key_frame_request_ = true;
    SchedulePendingFrame();
  }

""")
text = ('#include "remote_desktop/shared/runtime.h"\n'
        '#include "remote_desktop/shared/video_rate.h"\n'
        '#include "remote_desktop/shared/video_feedback.h"\n' + text)
text = change(text, "    frame_stats_->encode_ended_time = base::TimeTicks::Now();",
              """    frame_stats_->encode_ended_time = base::TimeTicks::Now();
    if (remote_desktop::measure_video_work.load()) {
      remote_desktop::video_work.encode_us +=
          (frame_stats_->encode_ended_time - frame_stats_->encode_started_time).InMicroseconds();
      ++remote_desktop::video_work.encodes;
    }""")
(dest / 'wrapper.cc').write_text(local_wrapper(text))
