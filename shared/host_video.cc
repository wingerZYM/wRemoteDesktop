#include "remote_desktop/shared/host_video.h"

#include "base/command_line.h"
#include "base/strings/stringprintf.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/runtime.h"
#include "remoting/protocol/ice_config.h"

namespace remote_desktop {
namespace {
// Only one Host in a session child. Reject any other controls pointer, e.g.
// callbacks from a previous connection while it is being drained.
thread_local HostVideo* current = nullptr;
constexpr int kIdleAudioHoldMs = 9000;
}  // namespace
HostVideo::HostVideo() = default;

bool HostVideo::Enabled() {
  auto mode = base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
      "wrd-adaptive-video");
  return mode == "observe" || mode == "on";
}

bool HostVideo::FeedbackEnabled() {
  const auto* cli = base::CommandLine::ForCurrentProcess();
  return Enabled() && (cli->HasSwitch("wrd-video-feedback") ||
                       cli->HasSwitch("wrd-video-fps") ||
                       cli->HasSwitch("wrd-video-resolution") ||
                       cli->HasSwitch("wrd-video-quality"));
}

bool HostVideo::QualityEnabled() {
  const auto* cli = base::CommandLine::ForCurrentProcess();
  return cli->GetSwitchValueASCII("wrd-adaptive-video") == "on" &&
         cli->HasSwitch("wrd-video-quality") &&
         cli->HasSwitch("wrd-video-fps") &&
         cli->HasSwitch("wrd-video-resolution");
}

bool HostVideo::StreamRelaysOnly(const remoting::protocol::IceConfig& config) {
  for (const auto& server : config.turn_servers) {
    if (server.ports.empty()) {
      return false;
    }
    for (const auto& port : server.ports) {
      if (port.proto != webrtc::PROTO_TCP && port.proto != webrtc::PROTO_TLS) {
        return false;
      }
    }
  }
  return !config.turn_servers.empty();
}

HostVideo* HostVideo::Find(Controls* controls) {
  return current && controls && current->key_ == controls ? current : nullptr;
}

void HostVideo::Attach(Controls* controls) {
  if (!Enabled()) {
    return;
  }
  const auto* command = base::CommandLine::ForCurrentProcess();
  write_ = command->GetSwitchValueASCII("wrd-adaptive-video") == "on";
  table_ = command->HasSwitch("wrd-video-size-table");
  refine_ = command->HasSwitch("wrd-video-refine");
  fixed_rate_ = command->HasSwitch("wrd-video-fixed-rate");
  options_ = {command->HasSwitch("wrd-video-fps"),
              command->HasSwitch("wrd-video-resolution"), QualityEnabled()};
  key_ = controls;
  current = this;
  H264Observation::Enable(!write_ || options_.quality);
}

void HostVideo::Detach() {
  if (current == this) {
    current = nullptr;
    H264Observation::Enable(false);
    stop_key_deadline_ms.store(0);
    measure_video_work.store(false);
    diagnostics::ResetSourceTiming();
    adaptive_video_fps.store(0);
    allow_refinement.store(false);
    allow_h264_refinement.store(false);
    limit_av1_extrapolation.store(false);
    ++refinement_epoch;
  }
  key_ = nullptr;
}

void HostVideo::ResetScale() {
  stop_key_deadline_ms.store(0);
  low_rate_ = false;
  idle_audio_until_ = burst_until_ = -1;
  last_capacity_ = scale_since_ = -1;
}

void HostVideo::Reset() {
  ++epoch_;
  initial_bps_ = 0;
  device_ = {};
  ResetScale();
  video_work.source_4k.store(false);
  adaptive_video_fps.store(0);
  load_ = {};
  sampled_ = {};
  measure_video_work.store(false);
  diagnostics::ClearAdaptation();
  diagnostics::ClearFeedback();
  policy_.Reset(kMaxVideoBps);
  allow_refinement.store(false);
  allow_h264_refinement.store(false);
  limit_av1_extrapolation.store(false);
  ++refinement_epoch;
  motion_ = video_motion_frames.load();
  video_work.quiet_tail.store(0);
  video_work.changed_captures.store(0);
  stream_ = visible_stream_ = 0;
  encoder_moving_ = capture_moving_ = false;
}

void HostVideo::InterruptDevice() {
  device_.Interrupt();
  video_work.quiet_tail.store(0);
  diagnostics::ResetSourceTiming();
  stop_key_deadline_ms.store(0);
  video_work.changed_captures.store(0);
}

void HostVideo::LocalPath(bool relay, std::string_view protocol) {
  if (!key_) {
    return;
  }
  local_ = PathOf(relay, protocol);
  Reset();
  measure_video_work.store(active() && FeedbackEnabled());
}

bool HostVideo::Receive(std::string_view wire) {
  auto next = Downlink::Parse(wire);
  const auto now = base::TimeTicks::Now();
  if (!next || next->generation <= down_.generation ||
      next->path == VideoPath::kUnknown ||
      (!received_.is_null() && now - received_ < base::Milliseconds(100))) {
    return false;
  }
  received_ = now;
  if (down_.generation) {
    Reset();
  }
  down_ = *next;
  measure_video_work.store(active() && FeedbackEnabled());
  Status(base::StringPrintf(
      "VIDEO_ROUTE generation=%u path=%d receive_limit=%d", down_.generation,
      static_cast<int>(down_.path), down_.limit));
  return true;
}

bool HostVideo::tcp() const {
  // The selected pair must contain a relay. A Viewer hint alone cannot
  // turn a direct connection into a TURN experiment.
  return StreamRelay(local_) ||
         (local_ == VideoPath::kUdp && StreamRelay(down_.path));
}

VideoRates HostVideo::Rates(bool relay,
                            std::string_view protocol,
                            int kbps,
                            std::optional<int> minimum,
                            std::optional<int> maximum) {
  if (!active()) {
    // Remote path information can tighten fixed limits even when local
    // ICE sees only a peer-reflexive address. It cannot enable adaptation.
    const bool stream = StreamRelay(down_.path);
    const bool remote_relay = stream || down_.path == VideoPath::kUdp;
    if (down_.limit && (!maximum || *maximum <= 0 || *maximum > down_.limit)) {
      maximum = down_.limit;
    }
    return VideoSendRates(relay || remote_relay, stream ? "tcp" : protocol,
                          kbps, minimum, maximum);
  }
  hard_ = TurnLimitBps(kbps);
  if (maximum && *maximum > 0) {
    hard_ = std::min(hard_, *maximum);
  }
  if (down_.limit) {
    hard_ = std::min(hard_, down_.limit);
  }
  policy_.Bound(hard_, low_rate_);
  const int cap =
      write_ && !fixed_rate_ ? policy_.cap() : std::min(hard_, kTcpVideoMaxBps);
  return {0, cap, std::min(kTcpVideoStartBps, cap)};
}

bool HostVideo::Sample(const VideoReading& reading,
                       const std::optional<VideoInterval>& sample) {
  if (!active()) {
    return false;
  }
  if (reading.time_ms <= time_ || reading.time_ms - time_ > 2000) {
    idle_audio_until_ = burst_until_ = last_capacity_ = scale_since_ = -1;
  }
  // The first interval after resizing cannot be differenced. A quiet
  // interval can also contain no RTP when the rate controller skips.
  // Bridge only one interval for refinement, never for a capacity raise.
  const bool quiet = sample && sample->duration_ms >= 500 &&
                     sample->duration_ms <= 1500 && !sample->retry_bytes &&
                     !sample->primary_bytes && !sample->pli;
  const bool resized =
      !sample && reading.encoded.generation != encoder_generation_;
  const bool rebase = (resized || quiet) && decision_.can_refine &&
                      allow_h264_refinement.load() && reading.rtt_ms &&
                      *reading.rtt_ms - decision_.baseline_ms < 20 &&
                      reading.time_ms > time_ &&
                      reading.time_ms - time_ <= 1500;
  encoder_generation_ = reading.encoded.generation;
  time_ = reading.time_ms;
  const int old = policy_.cap();
  if (!initial_bps_) {
    initial_bps_ = old;
  }
  const uint64_t motion = video_motion_frames.load();
  encoder_moving_ = motion > motion_ + 1;
  motion_ = motion;
  const bool measure = measure_video_work.load();
  const auto now = base::TimeTicks::Now();
  const bool expired = device_.Expired(now.since_origin().InMilliseconds());
  const auto changes = video_work.changed_captures.exchange(0);
  capture_moving_ = measure && visible_stream_ && !expired &&
                    reading.streams.size() == 1 && changes >= 3;
  decision_ = policy_.Tick(
      time_, reading.rtt_ms, sample, encoder_moving_,
      reading.streams.size() == 1 ? reading.available_bps : std::nullopt,
      capture_moving_);
  // Budget for real updates before spending the allocation on timer
  // repeats. Never change encoder behavior in observation or fixed mode.
  // Keep the guard through the whole recovery. Dropping it on the
  // first rise past 2 Mbit/s can starve the next real input again.
  limit_av1_extrapolation.store(
      write_ && !fixed_rate_ && reading.streams.size() == 1 &&
      (policy_.cap() <= 2000000 || policy_.below_recovery_limit()));
  bool drained = false;
  if (measure) {
    sampled_ = now;
    const auto captures = video_work.captures.exchange(0);
    // WebRTC can deliver accumulated damage after capture has stopped.
    // A backlog with no encoded output cannot establish new motion.
    const bool unchanged = changes == 0 && captures >= 3 &&
                           (!encoder_moving_ || (sample && !sample->frames));
    const bool in_burst = time_ < burst_until_;
    // The final changes can share an interval with the stop. Only the
    // burst response can use the quiet tail. Scaling and refinement still
    // require their original evidence.
    const auto tail = video_work.quiet_tail.exchange(0);
    const bool stopped =
        unchanged || (tail >= 8 && captures >= 8 && !capture_moving_ &&
                      sample && !sample->frames);
    UpdateNetworkScale(reading, sample, visible_stream_ && !expired, unchanged,
                       stopped);
    if (time_ >= burst_until_) {
      stop_key_deadline_ms.store(0);
    } else if (!in_burst && sample && !sample->keys && !sample->pli &&
               sample->duration_ms >= 500 && sample->duration_ms <= 1500) {
      // Replace stale predictions and queued RTX once, when the desktop
      // has already stopped. Do not raise the bandwidth allocation.
      stop_key_deadline_ms.store(now.since_origin().InMilliseconds() +
                                 kStopKeyLifetimeMs);
    }
    // At a sudden stop, a drained pacer may have no new RTP to sample.
    // Only an observed loss burst can open this short window. Require a
    // quiet capture interval and low absolute RTT before trying a delta.
    drained = time_ < burst_until_ &&
              time_ >= burst_until_ - kIdleAudioHoldMs + 2000 && unchanged &&
              sample && sample->duration_ms >= 500 &&
              sample->duration_ms <= 1500 && !sample->retry_bytes &&
              !sample->pli && reading.rtt_ms && *reading.rtt_ms < 60;
    const auto encodes = video_work.encodes.exchange(0);
    auto average = [](uint64_t us, uint64_t count) {
      return count ? static_cast<int>(std::min<uint64_t>(us / count, 2500000))
                   : 0;
    };
    load_ = {decision_.healthy && sample && !sample->keys &&
                 old == policy_.cap() && reading.streams.size() == 1 &&
                 captures > 0 && encodes > 0,
             encoder_moving_ || capture_moving_,
             sample && sample->duration_ms > 0
                 ? sample->frames * 1000.0 / sample->duration_ms
                 : 0.0,
             average(video_work.capture_us.exchange(0), captures),
             average(video_work.scale_us.exchange(0), captures),
             average(video_work.encode_us.exchange(0), encodes)};
    if (expired) {
      visible_stream_ = 0;
      device_.Interrupt();
      diagnostics::ClearFeedback();
    }
  }
  const bool refine = write_ && refine_ && decision_.healthy;
  const bool h264 =
      !fixed_rate_ && adaptive_video_fps.load() > 0 && visible_stream_ &&
      !expired && reading.streams.size() == 1 && reading.available_bps &&
      *reading.available_bps > 0 && *reading.available_bps <= 2000000 &&
      (decision_.can_refine || rebase || drained);
  const bool stop_h264 = allow_h264_refinement.exchange(h264) && !h264;
  if ((allow_refinement.exchange(refine) && !refine && !rebase) ||
      (stop_h264 && time_ >= burst_until_)) {
    ++refinement_epoch;
  }
  return write_ && !fixed_rate_ && policy_.cap() != old;
}

VideoTuning HostVideo::tuning() const {
  auto result = device_.tuning();
  if (low_rate_) {
    result.scale_percent = 50;
  }
  return result;
}

void HostVideo::UpdateNetworkScale(const VideoReading& reading,
                                   const std::optional<VideoInterval>& sample,
                                   bool visible,
                                   bool unchanged,
                                   bool stopped) {
  // If WebRTC can barely deliver one large frame, neither the bandwidth
  // estimate nor the encoder allocation can recover. Reduce the work per
  // frame without raising the transport floor or resetting the estimate.
  const auto quality = device_.tuning().quality;
  const int available = reading.available_bps.value_or(0);
  const bool eligible =
      !fixed_rate_ && adaptive_video_fps.load() > 0 &&
      (quality == Quality::kAuto || quality == Quality::kSmooth);
  // WebRTC may cut its estimate on loss before an RTT sample arrives.
  // Only adjust pixel count in that case, not the congestion thresholds.
  if (eligible && capture_moving_ && available >= 1500000) {
    last_capacity_ = time_;
  }
  const bool dropped = last_capacity_ >= 0 && time_ >= last_capacity_ &&
                       time_ - last_capacity_ <= 60000;
  const bool low_bandwidth = available > 0 && available < 800000;
  const bool starved =
      (dropped || policy_.below_recovery_limit()) && policy_.cap() >= 1500000 &&
      low_bandwidth && capture_moving_ && sample &&
      sample->duration_ms >= 500 && sample->duration_ms <= 2000 &&
      sample->frames <= static_cast<uint64_t>(5 * sample->duration_ms / 1000);
  const bool resumed = available >= std::min(1300000, policy_.cap() * 3 / 4) &&
                       decision_.healthy && sample && sample->primary_bytes &&
                       sample->frames > sample->keys;
  if (!eligible || !visible || reading.streams.size() != 1 || !low_bandwidth) {
    idle_audio_until_ = burst_until_ = -1;
  } else if (!stopped || low_rate_) {
    burst_until_ = -1;
  } else if (time_ >= burst_until_ && dropped &&
             time_ - last_capacity_ <= 5000 && sample &&
             sample->retry_bytes >= 4096 && decision_.retry_permille >= 100) {
    // The desktop stopped before the two-second resize threshold. A
    // recent moving stream and actual loss, not inactivity, qualify it.
    burst_until_ = time_ + kIdleAudioHoldMs;
    last_capacity_ = -1;  // Require a new moving high-rate sample to re-arm.
  }
  if (!eligible || !visible || reading.streams.size() != 1 ||
      !(low_rate_ ? (resumed || unchanged) : starved)) {
    scale_since_ = -1;
    return;
  }
  if (scale_since_ < 0) {
    scale_since_ = time_;
  }
  // One quiet capture interval is enough to restore text resolution.
  if ((low_rate_ && unchanged) ||
      time_ - scale_since_ >= (low_rate_ ? 3000 : 2000)) {
    // Releasing the silent Opus reservation and resizing together can
    // leave only ~30 kbps for the new full-size IDR and its refinements.
    // Briefly retain the existing limit when restoring the full size.
    idle_audio_until_ =
        low_rate_ && unchanged && low_bandwidth ? time_ + kIdleAudioHoldMs : -1;
    low_rate_ = !low_rate_;
    scale_since_ = -1;
    device_.Interrupt();
  }
}

bool HostVideo::ReceiveQuality(std::string_view wire) {
  const auto fields = ParseFields<4>(wire);
  if (!write() || !options_.quality || !visible_stream_ || !fields) {
    return false;
  }
  auto [route, stream, sequence, mode] = *fields;
  auto options = options_;
  options.source_4k = video_work.source_4k.load();
  if (route != down_.generation || stream != visible_stream_ ||
      mode > static_cast<uint32_t>(Quality::kNative) ||
      !device_.SelectQuality(
          base::TimeTicks::Now().since_origin().InMilliseconds(), sequence,
          static_cast<Quality>(mode), options)) {
    return false;
  }
  ResetScale();
  adaptive_video_fps.store(tuning().fps);
  Status(base::StringPrintf("VIDEO_QUALITY seq=%u mode=%u fps=%d", sequence,
                            mode, tuning().fps));
  return true;
}

bool HostVideo::ReceiveFeedback(std::string_view wire, bool modes) {
  if (!active() || !FeedbackEnabled()) {
    return false;
  }
  auto feedback = VideoFeedback::Parse(wire);
  auto now = base::TimeTicks::Now();
  auto load = load_;
  if (low_rate_ || sampled_.is_null() || now - sampled_ > base::Seconds(2)) {
    load.stable = false;
  }
  auto options = options_;
  options.quality &= modes;
  options.source_4k = video_work.source_4k.load();
  if (!feedback || !device_.Push(now.since_origin().InMilliseconds(),
                                 down_.generation, *feedback, load, options)) {
    return false;
  }
  const uint32_t visible = feedback->visible ? feedback->stream : 0;
  if (!options.quality || feedback->quality == Quality::kDetail ||
      feedback->quality == Quality::kNative || feedback->stream != stream_) {
    ResetScale();
  }
  stream_ = feedback->stream;
  if (visible_stream_ != visible) {
    diagnostics::ResetSourceTiming();
    stop_key_deadline_ms.store(0);
    allow_h264_refinement.store(false);
    ++refinement_epoch;
    idle_audio_until_ = burst_until_ = scale_since_ = -1;
    video_work.changed_captures.store(0);
    video_work.quiet_tail.store(0);
    visible_stream_ = visible;
  }
  adaptive_video_fps.store(write_ && options.quality ? tuning().fps : 0);
  const char* reason = low_rate_ ? "low-rate" : device_.reason();
  diagnostics::DeviceFeedback(*feedback, tuning(), reason, load);
  Status(base::StringPrintf(
      "VIDEO_FEEDBACK seq=%u stream=%u reason=%s complete=%u submitted=%u "
      "decoded=%u "
      "painted=%u visible=%d fps=%d scale=%d mode=%u",
      feedback->sequence, feedback->stream, reason, feedback->complete,
      feedback->submitted, feedback->decoded, feedback->painted,
      int(feedback->visible), tuning().fps, tuning().scale_percent,
      static_cast<unsigned>(tuning().quality)));
  return true;
}

void HostVideo::Failed(int safe) {
  diagnostics::ResetSourceTiming();
  stop_key_deadline_ms.store(0);
  limit_av1_extrapolation.store(false);
  policy_.Reset(safe);
  policy_.Bound(hard_);
  allow_refinement.store(false);
  allow_h264_refinement.store(false);
  ++refinement_epoch;
}

void HostVideo::Log(int applied, bool ok) const {
  if (!active()) {
    return;
  }
  const char* mode = !write_ ? "observe" : fixed_rate_ ? "fixed" : "on";
  diagnostics::Adaptation(
      NetworkReason(decision_.state), mode, epoch_, hard_, initial_bps_,
      decision_.cap, applied, ok, decision_.baseline_ms, decision_.excess_ms,
      decision_.retry_permille, encoder_moving_, capture_moving_,
      refined_frames.load());
  Status(base::StringPrintf(
      "VIDEO_ADAPT elapsed_ms=%lld epoch=%u mode=%s reason=%s motion=%d "
      "hard=%d proposed=%d applied=%d ok=%d baseline_ms=%d excess_ms=%d "
      "retry_permille=%d",
      static_cast<long long>(time_), epoch_, mode,
      NetworkReason(decision_.state), int(encoder_moving_ || capture_moving_),
      hard_, decision_.cap, applied, int(ok), decision_.baseline_ms,
      decision_.excess_ms, decision_.retry_permille));
}
}  // namespace remote_desktop
