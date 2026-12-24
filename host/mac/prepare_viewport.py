"""Adapt the Mac host's connection and stream without changing Chromium's ABI."""
from pathlib import Path
import sys

host, connection_h, connection_cc, stream_h, stream_cc, output = map(Path, sys.argv[1:])
output.mkdir(parents=True, exist_ok=True)

def replace(source, old, new):
    if source.count(old) != 1:
        raise ValueError("Review upstream viewport integration: " + old)
    return source.replace(old, new)

def connection(source):
    return source.replace("WebrtcConnectionToClient", "MacViewportConnection").replace(
        "REMOTING_PROTOCOL_WEBRTC_CONNECTION_TO_CLIENT_H_", "WRD_MAC_VIEWPORT_CONNECTION_H_").replace(
        '"remoting/protocol/webrtc_connection_to_client.h"', '"viewport_connection.h"')

def stream(source):
    return source.replace("WebrtcVideoStream", "MacViewportStream").replace(
        "REMOTING_PROTOCOL_WEBRTC_VIDEO_STREAM_H_", "WRD_MAC_VIEWPORT_STREAM_H_").replace(
        '"remoting/protocol/webrtc_video_stream.h"', '"viewport_stream.h"')

(output / "viewport_host.cc").write_text(connection(host.read_text()))
h = connection(connection_h.read_text())
h = replace(h, "class WebrtcVideoEncoderFactory;", "class WebrtcVideoEncoderFactory;\nclass MacViewportStream;")
h = replace(h, "  std::unique_ptr<Session> session_;", """  // The plugin outlives the session that borrows it.
  remote_desktop::ViewportHandshake viewport_{false};
  scoped_refptr<remote_desktop::CaptureViewport> capture_viewport_ =
      base::MakeRefCounted<remote_desktop::CaptureViewport>();
  std::optional<int> preferred_min_;
  std::optional<int> preferred_max_;
  bool seeded_bitrate_ = false;
  bool tcp_relay_ = false;
  int frame_rate_ = 30;
  remote_desktop::VideoTuning tuning_;
  std::vector<base::WeakPtr<MacViewportStream>> streams_;
  void ApplyViewportBudget();
  void StreamBudget(const MacViewportStream* stream, int cap);
  std::map<const MacViewportStream*, int> stream_caps_;
  std::unique_ptr<Session> session_;""")
h = replace(h, "  ~MacViewportConnection()", """  void SetViewport(remote_desktop::VideoViewport size);
  void SetViewerBitrates(std::optional<int> minimum, std::optional<int> maximum);
  void SetViewportFrameRate(int fps);
  void ApplyDeviceTuning(remote_desktop::VideoTuning tuning);
  ~MacViewportConnection()""")
(output / "viewport_connection.h").write_text('#include <map>\n#include <vector>\n#include "remote_desktop/shared/video_feedback.h"\n#include "remote_desktop/host/mac/viewport_frame.h"\n' + h)

cc = stream(connection(connection_cc.read_text()))
cc = replace(cc, "  session_->SetEventHandler(this);", """  if (remote_desktop::ViewportEncodingEnabled())
    session_->AddPlugin(&viewport_);
  session_->SetEventHandler(this);""")
cc = '#include "remote_desktop/shared/host_video.h"\n#include "remote_desktop/shared/video_rate.h"\n' + cc
cc = replace(cc, "  event_handler_->OnRouteChange(channel_name, route);", """  tcp_relay_ = remote_desktop::IsTcpRelay(
      route.type == TransportRoute::RELAY, transport_->transport_protocol());
  ApplyDeviceTuning({});
  ApplyViewportBudget();
  event_handler_->OnRouteChange(channel_name, route);""")
cc = replace(cc, "  stream->set_video_stats_dispatcher", """
  stream->capture_viewport = capture_viewport_;
  std::erase_if(streams_, [](const auto& weak) { return !weak; });
  streams_.push_back(stream->WeakStream());
  stream->frame_limit = tuning_.fps < 30 ? tuning_.fps : 0;
  stream->use_table = base::BindRepeating([](base::WeakPtr<MacViewportConnection> self) {
    if (!self) return false;
    auto* video = remote_desktop::HostVideo::Find(self->transport_.get());
    return video && video->table();
  }, weak_factory_.GetWeakPtr());
  stream->budget_changed = base::BindRepeating(&MacViewportConnection::StreamBudget,
                                                weak_factory_.GetWeakPtr(), stream.get());
  ApplyViewportBudget();
  stream->set_video_stats_dispatcher""")
(output / "viewport_connection.cc").write_text(cc)

h = stream(stream_h.read_text())
h = replace(h, "  void Start(webrtc::ScreenId", """  scoped_refptr<remote_desktop::CaptureViewport> capture_viewport;
  base::RepeatingCallback<void(int)> budget_changed;
  base::RepeatingCallback<bool()> use_table;
  base::WeakPtr<MacViewportStream> WeakStream() { return weak_factory_.GetWeakPtr(); }
  int frame_limit = 0;
  void Start(webrtc::ScreenId""")
h = replace(h, "  const SessionOptions session_options_;", """  int last_cap_ = 0;
  int last_framerate_ = 0;
  remote_desktop::VideoViewport last_request_;
  const SessionOptions session_options_;""")
(output / "viewport_stream.h").write_text('#include "remote_desktop/host/mac/viewport_frame.h"\n' + h)
cc = stream(stream_cc.read_text()).replace("VideoCodecToProtoEnum(", "ViewportVideoCodecToProtoEnum(")
cc = replace(cc, "MacViewportStream::~MacViewportStream() {", """MacViewportStream::~MacViewportStream() {
  if (budget_changed && last_cap_)
    budget_changed.Run(0);""")
cc = replace(cc, "  target_framerate_ = framerate;", """  if (frame_limit)
    framerate = std::min(framerate, frame_limit);
  target_framerate_ = framerate;""")
cc = replace(cc, "  auto framerate = wants.max_framerate_fps;", """  auto framerate = wants.max_framerate_fps;
  if (frame_limit)
    framerate = std::min(framerate, frame_limit);""")
cc = replace(cc, '    LOG(WARNING) << "No transceiver, can\'t set updated framerate.";',
             '    return;')  # OnSinkAddedOrUpdated applies the saved target on attach.
# Resize on the capture sequence, after reporting native geometry. A slow
# resample must not block input, data channels or RTP on the connection.
cc = replace(cc, "  Core(webrtc::ScreenId screen_id,",
             "  Core(scoped_refptr<remote_desktop::CaptureViewport> viewport, webrtc::ScreenId screen_id,")
cc = replace(cc, "MacViewportStream::Core::Core(webrtc::ScreenId screen_id,",
             "MacViewportStream::Core::Core(scoped_refptr<remote_desktop::CaptureViewport> viewport, webrtc::ScreenId screen_id,")
cc = replace(cc, "    : screen_id_(screen_id),", "    : viewport_(std::move(viewport)), screen_id_(screen_id),")
cc = replace(cc, "  // The current frame size.", """  scoped_refptr<remote_desktop::CaptureViewport> viewport_;
  remote_desktop::ViewportFrames frames_;
  base::TimeTicks next_viewport_sample_;
  // The current frame size.""")
cc = replace(cc, "std::make_unique<Core>(screen_id,", "std::make_unique<Core>(capture_viewport, screen_id,")
cc = replace(cc, "  scheduler_->OnFrameCaptured(frame.get());", """  scheduler_->OnFrameCaptured(frame.get());
  const auto request = viewport_->data.load();
  const auto original = frame->size();
  const bool measure = remote_desktop::measure_video_work.load();
  // Count source damage before scaling, forced refreshes and WebRTC drops.
  if (measure) {
    remote_desktop::diagnostics::SourceCapture(
        current_frame_stats_->capture_ended_time.since_origin().InMilliseconds(),
        !frame->updated_region().is_empty());
    if (frame->updated_region().is_empty()) {
      ++remote_desktop::video_work.quiet_tail;
    } else {
      remote_desktop::video_work.quiet_tail.store(0);
      remote_desktop::stop_key_deadline_ms.store(0);
      ++remote_desktop::video_work.changed_captures;
    }
  }
  const auto begin = (measure || request.valid()) ? base::TimeTicks::Now() : base::TimeTicks();
  // Track native dimensions too so switching off scaling invalidates the full frame.
  frame = frames_.Prepare(std::move(frame), request);
  if (!frame)
    return;
  if (measure) {
    remote_desktop::video_work.source_4k.store(
        int64_t{original.width()} * original.height() >= 3840 * 2160);
    remote_desktop::video_work.capture_us +=
        (current_frame_stats_->capture_ended_time -
         current_frame_stats_->capture_started_time).InMicroseconds();
    remote_desktop::video_work.scale_us +=
        (base::TimeTicks::Now() - begin).InMicroseconds();
    ++remote_desktop::video_work.captures;
  }
  if (request.valid()) {
    const auto scaled = base::TimeTicks::Now();
    if (scaled >= next_viewport_sample_) {
      remote_desktop::diagnostics::VideoViewportSample(
          original.width(), original.height(), request.width, request.height,
          (scaled - begin).InMillisecondsF());
      next_viewport_sample_ = scaled + base::Seconds(1);
    }
  }""")
for marker in ("  if (!frame || frame->size().is_empty()) {",
               "void MacViewportStream::Core::Pause(bool pause) {",
               "void MacViewportStream::Core::SelectSource(webrtc::ScreenId id) {"):
    indent = "    " if marker.startswith("  if") else "  "
    cc = replace(cc, marker, marker + "\n" + indent +
                 "remote_desktop::diagnostics::ResetSourceTiming();")
cc = replace(cc, "  video_track_source_->SendCapturedFrame(std::move(desktop_frame),", """  const auto request = capture_viewport->data.load();
  if (!request.valid()) {
    last_cap_ = 0;
    last_request_ = {};
  } else {
    const auto size = desktop_frame->size();
    const int cap = use_table.Run() ? remote_desktop::PixelBudget(size.width(), size.height(), target_framerate_) : remote_desktop::ViewportBitrateLimit(
        {size.width(), size.height()}, target_framerate_);
    if (last_cap_ != cap || last_request_ != request || last_framerate_ != target_framerate_) {
      last_cap_ = cap;
      last_request_ = request;
      last_framerate_ = target_framerate_;
      budget_changed.Run(cap);
    }
  }
  video_track_source_->SendCapturedFrame(std::move(desktop_frame),""")
(output / "viewport_stream.cc").write_text('#include "remote_desktop/shared/video_feedback.h"\n#include "remote_desktop/shared/adaptive_video.h"\n#include "remote_desktop/shared/diagnostics.h"\n' + cc)
