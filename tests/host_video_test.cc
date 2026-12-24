#include "remote_desktop/shared/host_video.h"
#include "testing/gtest/include/gtest/gtest.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>

#include "base/at_exit.h"
#include "base/auto_reset.h"
#include "base/command_line.h"
#include "base/time/time_override.h"
#include "remote_desktop/shared/desktop_field_trials.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/ice_timing.h"
#include "remote_desktop/shared/system_audio.h"
#include "remote_desktop/tests/av1_repeat_trial.h"
#include "remoting/protocol/ice_config.h"
#include "remoting/protocol/peer_connection_controls.h"
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/p2p/base/ice_transport_internal.h"

namespace {
class Controls : public remoting::protocol::PeerConnectionControls {
 public:
  void SetPreferredBitrates(std::optional<int>, std::optional<int>) override {}
  void RequestIceRestart() override {}
  void RequestSdpRestart() override {}
};

void CheckAv1RepeatTrial() {
  using namespace remote_desktop::av1_trial;
  const Fields valid = {{"limit_bps", "2000000"},
                        {"sender_limit_bps", "2000000"},
                        {"limit_ok", "1"},
                        {"sender_ok", "1"},
                        {"sender_count", "1"},
                        {"sender_failures", "0"},
                        {"streams", "1"},
                        {"route", "relay"},
                        {"transport", "tcp"},
                        {"encoder_codec", "AV1"},
                        {"encoder_backend", "libaom"}};
  for (const auto& [key, value] : valid) {
    Fields missing = valid;
    missing.erase(key);
    EXPECT_TRUE(!Eligible(missing));
  }
  for (const auto& [key, value] : Fields{{"sender_limit_bps", "1575000"},
                                         {"limit_ok", "0"},
                                         {"sender_ok", "0"},
                                         {"sender_count", "2"},
                                         {"sender_failures", "1"},
                                         {"streams", "2"},
                                         {"route", "direct"},
                                         {"transport", "udp"},
                                         {"encoder_codec", "H264"},
                                         {"encoder_backend", "vea"}}) {
    Fields changed = valid;
    changed[key] = value;
    EXPECT_TRUE(!Eligible(changed));
  }
  auto capped = [&](const char* bps) {
    Fields fields = valid;
    fields["limit_bps"] = fields["sender_limit_bps"] = bps;
    return fields;
  };
  for (const char* invalid : {"", "0", "-1", "1x", "2000001", "5000000000"}) {
    EXPECT_TRUE(!Eligible(capped(invalid)));
  }
  RepeatTrial test;
  EXPECT_TRUE(!test.Sample(false, valid, 0));
  EXPECT_TRUE(!test.Extend(1));
  EXPECT_TRUE(test.Sample(true, valid, 1000));
  EXPECT_TRUE(test.Extend(2499));
  EXPECT_TRUE(!test.Extend(2500));
  EXPECT_TRUE(test.Sample(true, capped("1575000"), 3000));
  EXPECT_TRUE(!test.Sample(true, capped("5500000"), 3100));
  EXPECT_TRUE(!test.Extend(3200));
  EXPECT_TRUE(test.Sample(true, valid, 4000));
  test.Reset();
  EXPECT_TRUE(!test.Extend(4001));
  EXPECT_EQ(test.extensions(), 1);
}
}  // namespace

TEST(HostVideoTest, IceFailoverLeavesTimeForNewVideo) {
  webrtc::PeerConnectionInterface::RTCConfiguration config;
  const webrtc::IceConfig original(config);
  remote_desktop::ConfigureDesktopIce(config);
  const webrtc::IceConfig ice(config);
  ASSERT_TRUE(ice.IsValid().ok());
  EXPECT_EQ(ice.ice_inactive_timeout_or_default(),
            original.ice_inactive_timeout_or_default());
  const auto ping = ice.stable_writable_connection_ping_interval_or_default();
  const auto timeout = ice.ice_unwritable_timeout_or_default();
  const auto checks = ice.ice_unwritable_min_checks_or_default();
  EXPECT_GE(checks, 3);
  EXPECT_GE(ice.receiving_timeout_or_default(), 2 * ping);
  // Even a loss just after a successful probe needs room for the failed
  // checks and timeout, followed by decoding and at least one fresh tick.
  EXPECT_LE(std::max(checks * ping, ping + timeout),
            webrtc::TimeDelta::Seconds(3));
}

TEST(HostVideoTest, ViewerRelayBoundsDirectLookingPairWithoutAdaptation) {
  using namespace remote_desktop;
  for (auto path : {VideoPath::kUdp, VideoPath::kTcp, VideoPath::kTls}) {
    HostVideo video;
    ASSERT_TRUE(video.Receive(Downlink{1, path, 0}.Serialize()));
    EXPECT_FALSE(video.active());
    EXPECT_EQ(video.Rates(false, "udp", 3200, kLegacyVideoMinBps, {}).maximum,
              3200000);
    EXPECT_EQ(video.Rates(false, "udp", 12000, kLegacyVideoMinBps, {}).maximum,
              path == VideoPath::kUdp ? 12000000 : 5500000);
    EXPECT_FALSE(video.write());
  }
}

TEST(HostVideoTest, ViewerRouteChangeKeepsUserCapAndRejectsOldHints) {
  using namespace remote_desktop;
  static base::TimeTicks now;
  now = base::TimeTicks() + base::Hours(1);
  base::subtle::ScopedTimeClockOverrides clock(
      nullptr, [] { return now; }, nullptr);
  HostVideo video;
  const auto relay = Downlink{1, VideoPath::kTls, 5000000}.Serialize();
  const auto direct = Downlink{2, VideoPath::kDirect, 5000000}.Serialize();
  auto limit = [&] {
    return video.Rates(false, "udp", 3200, kLegacyVideoMinBps, {}).maximum;
  };
  ASSERT_TRUE(video.Receive(relay));
  EXPECT_EQ(limit(), 3200000);
  now += base::Milliseconds(250);
  ASSERT_TRUE(video.Receive(direct));
  EXPECT_EQ(limit(), 5000000);
  now += base::Milliseconds(250);
  EXPECT_FALSE(video.Receive(relay));
  EXPECT_EQ(limit(), 5000000);
}

TEST(HostVideoTest, FixedAndAdaptiveLimits) {
  using namespace remote_desktop;
  static_assert(IdleAudioBudget(true, false, false, {}) ==
                IdleAudioAction::kLimit);
  static_assert(IdleAudioBudget(true, true, false, {}) ==
                IdleAudioAction::kKeep);
  static_assert(IdleAudioBudget(true, false, false, 64000) ==
                IdleAudioAction::kKeep);
  static_assert(IdleAudioBudget(false, false, false, kIdleAudioBps) ==
                IdleAudioAction::kKeep);
  static_assert(IdleAudioBudget(true, true, true, kIdleAudioBps) ==
                IdleAudioAction::kRestore);
  static_assert(IdleAudioBudget(false, false, true, kIdleAudioBps) ==
                IdleAudioAction::kRestore);
  base::AtExitManager exit;
  CheckAv1RepeatTrial();
  auto* cli = base::CommandLine::ForCurrentProcess();
  base::AutoReset<base::CommandLine> restore(cli, *cli);
  Controls a, b;
  HostVideo original;
  original.Attach(&a);
  EXPECT_TRUE(!HostVideo::Find(&a));
  // Explicit off overrides all experimental switches. Observe may propose
  // a new rate, but the transport still sees the fixed cap.
  for (const char* mode : {"off", "observe"}) {
    cli->AppendSwitchASCII("wrd-adaptive-video", mode);
    cli->AppendSwitch("wrd-video-refine");
    cli->AppendSwitch("wrd-video-size-table");
    HostVideo probe;
    probe.Attach(&a);
    EXPECT_EQ(H264Observation::Enabled(), std::string_view(mode) == "observe");
    EXPECT_TRUE(!probe.write() && !probe.table());
    EXPECT_TRUE(!HostVideo::QualityEnabled());
    if (!HostVideo::Enabled()) {
      EXPECT_EQ(std::string_view(mode), "off");
      EXPECT_TRUE(!HostVideo::Find(&a));
    } else {
      EXPECT_EQ(std::string_view(mode), "observe");
      probe.LocalPath(true, "tcp");
      EXPECT_TRUE(probe.Receive("1,3,0"));
      EXPECT_TRUE(probe.active() && !probe.write() && !probe.table());
      auto cap = [&](int maximum) {
        return probe.Rates(true, "tcp", 12000, 0, maximum).maximum;
      };
      EXPECT_EQ(cap(2400000), 2400000);
      EXPECT_EQ(cap(8000000), 5500000);
      VideoReading reading;
      reading.rtt_ms = 10;
      for (int i = 1; i <= 5; ++i) {
        reading.time_ms = i * 1000;
        EXPECT_TRUE(!probe.Sample(reading, std::nullopt));
        EXPECT_EQ(cap(8000000), 5500000);
        probe.Log(5500000, true);
        const auto fields = diagnostics::Read().fields;
        EXPECT_EQ(fields.at("adaptive_mode"), "observe");
        EXPECT_EQ(fields.at("adaptive_write"), "0");
        EXPECT_EQ(fields.at("initial_bps"), "2400000");
        EXPECT_EQ(fields.at("proposed_bps"), "2400000");
        EXPECT_EQ(fields.at("applied_bps"), "5500000");
        EXPECT_TRUE(!allow_refinement.load() && !allow_h264_refinement.load());
        EXPECT_EQ(adaptive_video_fps.load(), 0);
      }
      probe.LocalPath(true, "tcp");
      EXPECT_EQ(cap(4200000), 4200000);
      reading.time_ms += 1000;
      EXPECT_TRUE(!probe.Sample(reading, std::nullopt));
      probe.Log(4200000, true);
      const auto fields = diagnostics::Read().fields;
      EXPECT_EQ(fields.at("initial_bps"), "4200000");
      probe.Detach();
      EXPECT_TRUE(!H264Observation::Enabled());
    }
    cli->RemoveSwitch("wrd-adaptive-video");
    cli->RemoveSwitch("wrd-video-refine");
    cli->RemoveSwitch("wrd-video-size-table");
  }
  cli->AppendSwitchASCII("wrd-adaptive-video", "on");
  // A low single-stream cap may slow AV1 timer repeats, never the
  // capturer. Do not carry that signal across a failure or route change.
  for (bool fixed : {false, true}) {
    if (fixed) {
      cli->AppendSwitch("wrd-video-fixed-rate");
    }
    HostVideo probe;
    probe.Attach(&a);
    probe.LocalPath(true, "tcp");
    EXPECT_TRUE(probe.Receive("1,3,0"));
    VideoReading input;
    input.streams["screen"] = {};
    auto sample = [&](int maximum) {
      probe.Rates(true, "tcp", 12000, 0, maximum);
      input.time_ms += 1000;
      probe.Sample(input, std::nullopt);
      return limit_av1_extrapolation.load();
    };
    EXPECT_TRUE(!sample(2000001));
    EXPECT_EQ(sample(2000000), !fixed);
    input.streams["second"] = {};
    EXPECT_TRUE(!sample(1575000));
    input.streams.erase("second");
    EXPECT_EQ(sample(1575000), !fixed);
    probe.Failed(1575000);
    EXPECT_TRUE(!limit_av1_extrapolation.load());
    EXPECT_EQ(sample(1575000), !fixed);
    probe.LocalPath(false, "udp");
    EXPECT_TRUE(!limit_av1_extrapolation.load());
    probe.Detach();
    cli->RemoveSwitch("wrd-video-fixed-rate");
  }
  // Same single-stream loss and recovery with only the feedback input varied.
  // Neither the quality menu nor device tuning participates in this trial.
  enum class Feedback { kOff, kUnsupported, kHidden, kExpired, kVisible };
  for (auto mode : {Feedback::kOff, Feedback::kUnsupported, Feedback::kHidden,
                    Feedback::kExpired, Feedback::kVisible}) {
    static base::TimeTicks now;
    now = base::TimeTicks::Now();
    base::subtle::ScopedTimeClockOverrides clock(
        nullptr, [] { return now; }, nullptr);
    if (mode != Feedback::kOff) {
      cli->AppendSwitch("wrd-video-feedback");
    }
    HostVideo probe;
    probe.Attach(&a);
    probe.LocalPath(true, "tcp");
    EXPECT_TRUE(!probe.write());
    EXPECT_TRUE(probe.Receive("1,3,0"));
    EXPECT_TRUE(probe.write() && !probe.table());
    EXPECT_EQ(measure_video_work.load(), mode != Feedback::kOff);
    EXPECT_TRUE(!HostVideo::QualityEnabled());
    auto cap = [&] { return probe.Rates(true, "tcp", 12000, 0, {}).maximum; };
    VideoReading input;
    input.streams["screen"] = {};
    VideoFeedback feedback;
    feedback.route = feedback.stream = 1;
    feedback.duration_ms = 1000;
    feedback.visible = mode != Feedback::kHidden;
    feedback.complete = feedback.submitted = feedback.decoded =
        feedback.painted = 24;
    auto tick = [&](bool loss) {
      now += base::Seconds(1);
      input.time_ms += 1000;
      input.available_bps = cap();
      input.rtt_ms = loss ? 130 : 10;
      if (mode != Feedback::kUnsupported &&
          (mode != Feedback::kExpired || !feedback.sequence)) {
        ++feedback.sequence;
        EXPECT_EQ(probe.ReceiveFeedback(feedback.Serialize(), false),
                  mode != Feedback::kOff);
      }
      video_work.changed_captures += 24;
      video_motion_frames += 24;
      const uint64_t bytes = int64_t{cap()} * 78 / 800;
      VideoInterval sample{1000, bytes, 24, 0, bytes, 0, 0, 0};
      if (loss) {
        sample.retry_bytes = 100000;
      }
      probe.Sample(input, sample);
      EXPECT_EQ(adaptive_video_fps.load(), 0);
      EXPECT_TRUE(!allow_h264_refinement.load());
      return cap();
    };
    EXPECT_EQ(tick(false), 5500000);
    EXPECT_EQ(tick(true), 3300000);
    EXPECT_TRUE(limit_av1_extrapolation.load());
    for (int i = 0; i < 10; ++i) {
      EXPECT_EQ(tick(false), 3300000);
    }
    int first = 0;
    int recovered = 0;
    for (int i = 1; i <= 20; ++i) {
      const int next = tick(false);
      EXPECT_LE(next, 5500000);
      if (!first && next > 3300000) {
        first = i;
      }
      if (!recovered && next == 5500000) {
        recovered = i;
      }
    }
    EXPECT_TRUE(!limit_av1_extrapolation.load());
    EXPECT_EQ(first, mode == Feedback::kVisible ? 2 : 5);
    EXPECT_EQ(recovered, mode == Feedback::kVisible ? 5 : 20);
    probe.Failed(2400000);
    EXPECT_EQ(cap(), 2400000);
    probe.LocalPath(false, "udp");
    EXPECT_TRUE(!probe.write() && !measure_video_work.load());
    probe.Detach();
    cli->RemoveSwitch("wrd-video-feedback");
  }
  cli->AppendSwitch("wrd-video-quality");
  EXPECT_TRUE(!HostVideo::QualityEnabled());
  cli->AppendSwitch("wrd-video-fps");
  cli->AppendSwitch("wrd-video-resolution");
  EXPECT_TRUE(HostVideo::QualityEnabled());
  // Old and mixed routes keep the low idle-traffic policy. Only a known
  // stream-only relay may inherit the upstream loss-recovery parameters.
  const auto env = webrtc::CreateEnvironment();
  constexpr char loss[] = "WebRTC-Bwe-LossBasedBweV2";
  DesktopFieldTrials original_trials(env, nullptr);
  EXPECT_TRUE(original_trials.Lookup(loss) == "PaddingDuration:0ms");
  auto stream_only = std::make_shared<std::atomic_bool>(false);
  DesktopFieldTrials trials(env, stream_only);
  EXPECT_TRUE(trials.Lookup(loss) == "PaddingDuration:0ms");
  stream_only->store(true);
  EXPECT_TRUE(trials.Lookup(loss) == env.field_trials().Lookup(loss));
  EXPECT_TRUE(trials.Lookup("WebRTC-Bwe-ProbingConfiguration") ==
              "alr_interval:30s");
  EXPECT_TRUE(original_trials.Lookup(loss) == "PaddingDuration:0ms");

  remoting::protocol::IceConfig ice;
  EXPECT_TRUE(!HostVideo::StreamRelaysOnly(ice));
  EXPECT_TRUE(ice.AddServer("turn:example.org?transport=tcp", "", ""));
  EXPECT_TRUE(ice.AddServer("turns:example.org", "", ""));
  EXPECT_TRUE(HostVideo::StreamRelaysOnly(ice));
  EXPECT_TRUE(ice.AddServer("turn:example.org", "", ""));
  EXPECT_TRUE(!HostVideo::StreamRelaysOnly(ice));
  HostVideo host;
  host.Attach(&a);
  EXPECT_TRUE(HostVideo::Find(&a) == &host && !HostVideo::Find(&b));
  EXPECT_TRUE(!host.check_relay_config(true));
  host.LocalPath(true, "udp");
  EXPECT_TRUE(!host.active());
  EXPECT_TRUE(host.Rates(true, "udp", 12000, 0, 5500000).start == 3000000);
  EXPECT_TRUE(!host.Receive("1,0,0"));
  EXPECT_TRUE(host.Receive("1,3,0"));
  EXPECT_TRUE(host.write());
  EXPECT_TRUE(!host.Receive("1,3,12000000"));
  auto rates = [&](int cap) { return host.Rates(true, "udp", 12000, 0, cap); };
  const auto epoch = host.epoch();
  EXPECT_TRUE(rates(6220800).maximum == 5500000);
  EXPECT_TRUE(rates(2764800).maximum == 2764800);
  EXPECT_TRUE(rates(6220800).maximum == 2764800);
  EXPECT_TRUE(host.epoch() == epoch && host.tcp());
  VideoReading r;
  r.rtt_ms = 10;
  VideoInterval good{1000, 0, 30, 0, 1000000, 0, 0, 0};
  for (int i = 1; i <= 5; ++i) {
    r.time_ms = i * 1000;
    video_motion_frames += 10;
    EXPECT_TRUE(host.Sample(r, good) == (i == 5));
  }
  EXPECT_TRUE(rates(6220800).maximum == 3179520);
  const std::string data = "1,1,1,1000,1,3,25,25,25,25,10000,2000,0,0,0,0,1";
  EXPECT_TRUE(!host.ReceiveFeedback(data, false));
  EXPECT_EQ(adaptive_video_fps.load(), 0);
  EXPECT_TRUE(host.ReceiveFeedback(data, true));
  EXPECT_TRUE(host.tuning().quality == Quality::kNative);
  EXPECT_EQ(adaptive_video_fps.load(), 30);
  for (auto bad :
       {"1,1,1", "1,1,1,4", "2,1,1,1", "1,2,1,1", "1,1,2,1", "1,1,1,3"}) {
    EXPECT_TRUE(!host.ReceiveQuality(bad));
  }
  EXPECT_TRUE(host.ReceiveQuality("1,1,1,0"));
  EXPECT_TRUE(!host.ReceiveQuality("1,1,1,3"));
  EXPECT_TRUE(host.tuning().quality == Quality::kAuto);
  EXPECT_TRUE(!host.ReceiveFeedback(data, true));
  host.LocalPath(true, "udp");
  EXPECT_TRUE(host.epoch() != epoch && host.tuning() == VideoTuning{});
  EXPECT_EQ(adaptive_video_fps.load(), 0);
  EXPECT_TRUE(rates(6220800).maximum == 5500000);
  EXPECT_TRUE(!diagnostics::Read().fields.contains("device_reason"));
  r.streams["screen"] = {};
  r.rtt_ms = 10;
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, good));
  const VideoInterval stalled{1000, 0, 0, 0, 75384, 189806, 0, 0};
  auto sample = [&](int changes) {
    video_work.changed_captures += changes;
    r.time_ms += 1000;
    r.rtt_ms = 208;
    return host.Sample(r, stalled);
  };
  EXPECT_TRUE(!sample(30));  // No visible feedback on this route yet.
  EXPECT_TRUE(host.ReceiveFeedback(data, true));
  EXPECT_TRUE(!sample(2));
  video_work.changed_captures += 30;
  host.InterruptDevice();
  EXPECT_TRUE(!sample(0));
  r.streams["other"] = {};
  EXPECT_TRUE(!sample(30));
  r.streams.erase("other");
  EXPECT_TRUE(!sample(0));
  EXPECT_TRUE(sample(3));
  EXPECT_TRUE(rates(6220800).maximum == 3300000);
  host.LocalPath(true, "udp");
  EXPECT_TRUE(
      host.ReceiveFeedback("1,1,1,1000,0,0,0,0,0,0,0,0,0,0,0,0,1", true));
  r.rtt_ms = 10;
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, good));
  EXPECT_TRUE(!sample(30));  // Hidden viewer.
  EXPECT_EQ(adaptive_video_fps.load(), 30);
  EXPECT_TRUE(!host.ReceiveFeedback(data, true));
  host.LocalPath(true, "udp");
  const std::string visible = "1,1,1,1000,1,0,0,0,0,0,0,0,0,0,0,0,1";
  EXPECT_TRUE(host.ReceiveFeedback(visible, false));
  EXPECT_EQ(adaptive_video_fps.load(), 0);  // No quality negotiation.
  host.LocalPath(true, "udp");
  EXPECT_TRUE(host.ReceiveFeedback(visible, true));
  EXPECT_TRUE(rates(6220800).maximum == 5500000);
  r.rtt_ms = 10;
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, good));
  r.available_bps = 300000;
  EXPECT_TRUE(sample(30));
  EXPECT_TRUE(!sample(30));
  EXPECT_EQ(host.tuning().scale_percent, 100);
  EXPECT_TRUE(!sample(30));
  EXPECT_EQ(host.tuning().scale_percent, 50);
  EXPECT_EQ(rates(2100000).maximum, 2100000);
  r.available_bps = 1700000;
  r.rtt_ms = 10;
  for (int i = 0; i < 12; ++i) {
    r.time_ms += 1000;
    video_work.changed_captures += 30;
    video_motion_frames += 20;
    EXPECT_TRUE(!host.Sample(r, good));
  }
  EXPECT_EQ(host.tuning().scale_percent, 100);
  EXPECT_EQ(rates(6220800).maximum, 2100000);  // No bitrate reset.

  // A WebRTC drop alone can starve the encoder. Require earlier capacity
  // on this route, real motion and a visible, negotiated viewer.
  host.LocalPath(true, "udp");
  EXPECT_TRUE(host.ReceiveFeedback(visible, true));
  EXPECT_EQ(rates(6220800).maximum, 5500000);
  const VideoInterval sparse{1000, 18000, 1, 0, 18000, 0, 0, 0};
  auto estimate = [&](int bps) {
    r.time_ms += 1000;
    r.available_bps = bps;
    video_work.changed_captures += 30;
    video_motion_frames += 10;
    EXPECT_TRUE(!host.Sample(r, sparse));
  };
  for (int i = 0; i < 4; ++i) {
    estimate(350000);
  }
  EXPECT_TRUE(!host.low_rate());
  estimate(2500000);
  estimate(300000);
  estimate(300000);
  EXPECT_TRUE(!host.low_rate());
  estimate(300000);
  EXPECT_TRUE(host.low_rate());
  EXPECT_EQ(rates(2100000).maximum, 2100000);
  EXPECT_EQ(host.tuning().scale_percent, 50);
  EXPECT_TRUE(allow_h264_refinement.load());
  r.time_ms += 1000;
  video_work.captures = 1;
  EXPECT_TRUE(!host.Sample(r, sparse));
  EXPECT_TRUE(host.low_rate());
  r.time_ms += 1000;
  video_work.captures = 20;
  EXPECT_TRUE(!host.Sample(r, sparse));
  EXPECT_TRUE(!host.low_rate());
  EXPECT_TRUE(host.retain_idle_audio_limit());
  EXPECT_TRUE(allow_h264_refinement.load());
  auto quiet = [&] {
    r.time_ms += 1000;
    video_work.captures = 20;
    EXPECT_TRUE(!host.Sample(r, sparse));
  };
  for (int i = 0; i < 8; ++i) {
    quiet();
    EXPECT_TRUE(host.retain_idle_audio_limit());
  }
  quiet();
  EXPECT_TRUE(!host.retain_idle_audio_limit());
  estimate(300000);
  estimate(300000);
  estimate(300000);
  EXPECT_TRUE(host.low_rate());
  quiet();
  EXPECT_TRUE(!host.low_rate() && host.retain_idle_audio_limit());
  estimate(800000);
  EXPECT_TRUE(!host.retain_idle_audio_limit());
  estimate(2500000);
  EXPECT_TRUE(!allow_h264_refinement.load());
  estimate(1300000);
  EXPECT_TRUE(allow_h264_refinement.load());
  VideoInterval silent;
  silent.duration_ms = 1000;
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, silent));
  EXPECT_TRUE(allow_h264_refinement.load());
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, silent));
  EXPECT_TRUE(!allow_h264_refinement.load());
  estimate(1300000);
  silent.pli = 1;
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, silent));
  EXPECT_TRUE(!allow_h264_refinement.load());
  estimate(1300000);
  auto rebase = [&](int delay, int rtt) {
    ++r.encoded.generation;
    r.time_ms += delay;
    r.rtt_ms = rtt;
    EXPECT_TRUE(!host.Sample(r, std::nullopt));
    r.rtt_ms = 10;
    return allow_h264_refinement.load();
  };
  r.time_ms += 1000;
  EXPECT_TRUE(!host.Sample(r, std::nullopt));
  EXPECT_TRUE(!allow_h264_refinement.load());
  estimate(1300000);
  EXPECT_TRUE(rebase(1000, 29));
  EXPECT_TRUE(!rebase(1000, 10));
  estimate(1300000);
  EXPECT_TRUE(!rebase(1000, 30));
  estimate(1300000);
  EXPECT_TRUE(!rebase(1501, 10));
  estimate(1300000);
  EXPECT_TRUE(allow_h264_refinement.load());
  // Stop immediately after a drop, too soon for a resize. The next
  // intervals contain only retransmissions, then no RTP at all.
  estimate(2500000);
  auto stopped = [&](int retry, int rtt, int pli = 0) {
    r.time_ms += 1000;
    r.available_bps = 350000;
    r.rtt_ms = rtt;
    video_work.captures = 20;
    VideoInterval interval{1000};
    interval.retry_bytes = retry;
    interval.pli = pli;
    EXPECT_TRUE(!host.Sample(r, interval));
  };
  stopped(0, 10);
  EXPECT_TRUE(!host.limit_idle_audio());
  EXPECT_TRUE(!stop_key_deadline_ms.load());
  video_work.changed_captures = 1;
  video_work.quiet_tail = 7;
  stopped(4096, 300);
  EXPECT_TRUE(!host.limit_idle_audio() && !stop_key_deadline_ms.load());
  video_motion_frames += 4;  // Delayed encoder inputs, no new capture.
  stopped(4096, 300);
  auto deadline = stop_key_deadline_ms.load();
  EXPECT_TRUE(deadline > 0);
  EXPECT_TRUE(TakeStopKey(deadline - 10) == deadline - kStopKeyLifetimeMs);
  EXPECT_TRUE(!TakeStopKey(deadline - 5));
  stop_key_deadline_ms.store(deadline);
  EXPECT_TRUE(!TakeStopKey(deadline));
  stop_key_deadline_ms.store(deadline);
  EXPECT_TRUE(!TakeStopKey(deadline - kStopKeyLifetimeMs - 1));
  stop_key_deadline_ms.store(deadline);
  EXPECT_TRUE(TakeStopKey(deadline - kStopKeyLifetimeMs) ==
              deadline - kStopKeyLifetimeMs);
  EXPECT_TRUE(host.limit_idle_audio() && !host.low_rate());
  EXPECT_TRUE(!allow_h264_refinement.load());
  stopped(0, 10);
  EXPECT_TRUE(!allow_h264_refinement.load());
  EXPECT_TRUE(!stop_key_deadline_ms.load());
  stopped(0, 60);
  EXPECT_TRUE(!allow_h264_refinement.load());
  stopped(0, 59);
  EXPECT_TRUE(allow_h264_refinement.load());
  stopped(0, 10, 1);
  EXPECT_TRUE(!allow_h264_refinement.load());
  stopped(1, 10);
  EXPECT_TRUE(!allow_h264_refinement.load());
  for (int i = 0; i < 3; ++i) {
    stopped(0, 10);
    EXPECT_TRUE(host.limit_idle_audio() && allow_h264_refinement.load());
  }
  stopped(0, 10);
  EXPECT_TRUE(!host.limit_idle_audio() && !allow_h264_refinement.load());
  estimate(2500000);
  stopped(4096, 320, 1);
  EXPECT_TRUE(!stop_key_deadline_ms.load());
  estimate(2500000);
  video_work.changed_captures = 2;
  video_work.quiet_tail = 8;
  stopped(4096, 320);
  EXPECT_TRUE(stop_key_deadline_ms.load());
  EXPECT_TRUE(host.limit_idle_audio());
  host.LocalPath(true, "udp");
  EXPECT_TRUE(!stop_key_deadline_ms.load());
  EXPECT_TRUE(!host.limit_idle_audio());
  EXPECT_TRUE(!allow_h264_refinement.load());
  EXPECT_TRUE(!host.low_rate());
  r.streams.clear();
  r.rtt_ms = 10;
  host.LocalPath(false, "udp");
  EXPECT_TRUE(!host.active() && !host.tcp());
  host.Detach();
  EXPECT_TRUE(!HostVideo::Find(&a) && !measure_video_work.load());

  cli->AppendSwitch("wrd-video-size-table");
  HostVideo dynamic;
  dynamic.Attach(&a);
  EXPECT_TRUE(!dynamic.check_relay_config(false));
  EXPECT_TRUE(dynamic.check_relay_config(true));
  dynamic.Detach();
  cli->AppendSwitch("wrd-video-fixed-rate");
  HostVideo fixed;
  fixed.Attach(&b);
  EXPECT_TRUE(!fixed.check_relay_config(true));
  fixed.LocalPath(true, "udp");
  EXPECT_TRUE(fixed.Receive("2,2,0"));
  EXPECT_TRUE(!fixed.active());
  fixed.LocalPath(true, "tls");
  EXPECT_TRUE(fixed.active());
  for (int i = 1; i <= 8; ++i) {
    r.time_ms = i * 1000;
    video_motion_frames += 10;
    EXPECT_TRUE(!fixed.Sample(r, good));
    EXPECT_TRUE(fixed.Rates(true, "tls", 12000, 0, {}).maximum == 5500000);
  }
  fixed.Detach();
  HostVideo limited;
  limited.Attach(&a);
  limited.LocalPath(true, "tcp");
  EXPECT_TRUE(limited.Receive("1,2,2400000"));
  EXPECT_TRUE(limited.Rates(true, "tcp", 12000, 0, {}).maximum == 2400000);
  EXPECT_TRUE(limited.Rates(true, "tcp", 300, 0, {}).maximum == 300000);
  limited.Detach();
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  return RUN_ALL_TESTS();
}
