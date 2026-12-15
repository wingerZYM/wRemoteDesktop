#include "remote_desktop/shared/host_video.h"

#include <atomic>
#include <cstdio>
#include <memory>

#include "base/at_exit.h"
#include "base/check.h"
#include "base/command_line.h"
#include "remote_desktop/shared/desktop_field_trials.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/system_audio.h"
#include "remoting/protocol/ice_config.h"
#include "remoting/protocol/peer_connection_controls.h"
#include "third_party/webrtc/api/environment/environment_factory.h"

namespace {
class Controls : public remoting::protocol::PeerConnectionControls {
 public:
  void SetPreferredBitrates(std::optional<int>, std::optional<int>) override {}
  void RequestIceRestart() override {}
  void RequestSdpRestart() override {}
};
}  // namespace

int main(int argc, char** argv) {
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
  base::CommandLine::Init(argc, argv);
  auto* cli = base::CommandLine::ForCurrentProcess();
  Controls a, b;
  HostVideo original;
  original.Attach(&a);
  CHECK(!HostVideo::Find(&a));
  // Explicit off overrides all experimental switches. Observe may propose
  // a new rate, but the transport still sees the fixed cap.
  for (const char* mode : {"off", "observe"}) {
    cli->AppendSwitchASCII("wrd-adaptive-video", mode);
    cli->AppendSwitch("wrd-video-refine");
    cli->AppendSwitch("wrd-video-size-table");
    HostVideo probe;
    probe.Attach(&a);
    CHECK(!probe.write() && !probe.table());
    CHECK(!HostVideo::QualityEnabled());
    if (!HostVideo::Enabled()) {
      CHECK_EQ(std::string_view(mode), "off");
      CHECK(!HostVideo::Find(&a));
    } else {
      CHECK_EQ(std::string_view(mode), "observe");
      probe.LocalPath(true, "tcp");
      CHECK(probe.Receive("1,3,0"));
      CHECK(probe.active() && !probe.write() && !probe.table());
      auto cap = [&](int maximum) {
        return probe.Rates(true, "tcp", 12000, 0, maximum).maximum;
      };
      CHECK_EQ(cap(2400000), 2400000);
      CHECK_EQ(cap(8000000), 5500000);
      VideoReading reading;
      reading.rtt_ms = 10;
      for (int i = 1; i <= 5; ++i) {
        reading.time_ms = i * 1000;
        CHECK(!probe.Sample(reading, std::nullopt));
        CHECK_EQ(cap(8000000), 5500000);
        probe.Log(5500000, true);
        const auto fields = diagnostics::Read().fields;
        CHECK_EQ(fields.at("adaptive_mode"), "observe");
        CHECK_EQ(fields.at("adaptive_write"), "0");
        CHECK_EQ(fields.at("initial_bps"), "2400000");
        CHECK_EQ(fields.at("proposed_bps"), "2400000");
        CHECK_EQ(fields.at("applied_bps"), "5500000");
        CHECK(!allow_refinement.load() && !allow_h264_refinement.load());
        CHECK_EQ(adaptive_video_fps.load(), 0);
      }
      probe.LocalPath(true, "tcp");
      CHECK_EQ(cap(4200000), 4200000);
      reading.time_ms += 1000;
      CHECK(!probe.Sample(reading, std::nullopt));
      probe.Log(4200000, true);
      const auto fields = diagnostics::Read().fields;
      CHECK_EQ(fields.at("initial_bps"), "4200000");
      probe.Detach();
    }
    cli->RemoveSwitch("wrd-adaptive-video");
    cli->RemoveSwitch("wrd-video-refine");
    cli->RemoveSwitch("wrd-video-size-table");
  }
  cli->AppendSwitchASCII("wrd-adaptive-video", "on");
  cli->AppendSwitch("wrd-video-quality");
  CHECK(!HostVideo::QualityEnabled());
  cli->AppendSwitch("wrd-video-fps");
  cli->AppendSwitch("wrd-video-resolution");
  CHECK(HostVideo::QualityEnabled());
  // Old and mixed routes keep the low idle-traffic policy. Only a known
  // stream-only relay may inherit the upstream loss-recovery parameters.
  const auto env = webrtc::CreateEnvironment();
  constexpr char loss[] = "WebRTC-Bwe-LossBasedBweV2";
  DesktopFieldTrials original_trials(env, nullptr);
  CHECK(original_trials.Lookup(loss) == "PaddingDuration:0ms");
  auto stream_only = std::make_shared<std::atomic_bool>(false);
  DesktopFieldTrials trials(env, stream_only);
  CHECK(trials.Lookup(loss) == "PaddingDuration:0ms");
  stream_only->store(true);
  CHECK(trials.Lookup(loss) == env.field_trials().Lookup(loss));
  CHECK(trials.Lookup("WebRTC-Bwe-ProbingConfiguration") == "alr_interval:30s");
  CHECK(original_trials.Lookup(loss) == "PaddingDuration:0ms");

  remoting::protocol::IceConfig ice;
  CHECK(!HostVideo::StreamRelaysOnly(ice));
  CHECK(ice.AddServer("turn:example.org?transport=tcp", "", ""));
  CHECK(ice.AddServer("turns:example.org", "", ""));
  CHECK(HostVideo::StreamRelaysOnly(ice));
  CHECK(ice.AddServer("turn:example.org", "", ""));
  CHECK(!HostVideo::StreamRelaysOnly(ice));
  HostVideo host;
  host.Attach(&a);
  CHECK(HostVideo::Find(&a) == &host && !HostVideo::Find(&b));
  CHECK(!host.check_relay_config(true));
  host.LocalPath(true, "udp");
  CHECK(!host.active());
  CHECK(host.Rates(true, "udp", 12000, 0, 5500000).start == 3000000);
  CHECK(!host.Receive("1,0,0"));
  CHECK(host.Receive("1,3,0"));
  CHECK(host.write());
  CHECK(!host.Receive("1,3,12000000"));
  auto rates = [&](int cap) { return host.Rates(true, "udp", 12000, 0, cap); };
  const auto epoch = host.epoch();
  CHECK(rates(6220800).maximum == 5500000);
  CHECK(rates(2764800).maximum == 2764800);
  CHECK(rates(6220800).maximum == 2764800);
  CHECK(host.epoch() == epoch && host.tcp());
  VideoReading r;
  r.rtt_ms = 10;
  VideoInterval good{1000, 0, 30, 0, 1000000, 0, 0, 0};
  for (int i = 1; i <= 5; ++i) {
    r.time_ms = i * 1000;
    video_motion_frames += 10;
    CHECK(host.Sample(r, good) == (i == 5));
  }
  CHECK(rates(6220800).maximum == 3179520);
  const std::string data = "1,1,1,1000,1,3,25,25,25,25,10000,2000,0,0,0,0,1";
  CHECK(!host.ReceiveFeedback(data, false));
  CHECK_EQ(adaptive_video_fps.load(), 0);
  CHECK(host.ReceiveFeedback(data, true));
  CHECK(host.tuning().quality == Quality::kNative);
  CHECK_EQ(adaptive_video_fps.load(), 30);
  for (auto bad :
       {"1,1,1", "1,1,1,4", "2,1,1,1", "1,2,1,1", "1,1,2,1", "1,1,1,3"}) {
    CHECK(!host.ReceiveQuality(bad));
  }
  CHECK(host.ReceiveQuality("1,1,1,0"));
  CHECK(!host.ReceiveQuality("1,1,1,3"));
  CHECK(host.tuning().quality == Quality::kAuto);
  CHECK(!host.ReceiveFeedback(data, true));
  host.LocalPath(true, "udp");
  CHECK(host.epoch() != epoch && host.tuning() == VideoTuning{});
  CHECK_EQ(adaptive_video_fps.load(), 0);
  CHECK(rates(6220800).maximum == 5500000);
  CHECK(!diagnostics::Read().fields.contains("device_reason"));
  r.streams["screen"] = {};
  r.rtt_ms = 10;
  r.time_ms += 1000;
  CHECK(!host.Sample(r, good));
  const VideoInterval stalled{1000, 0, 0, 0, 75384, 189806, 0, 0};
  auto sample = [&](int changes) {
    video_work.changed_captures += changes;
    r.time_ms += 1000;
    r.rtt_ms = 208;
    return host.Sample(r, stalled);
  };
  CHECK(!sample(30));  // No visible feedback on this route yet.
  CHECK(host.ReceiveFeedback(data, true));
  CHECK(!sample(2));
  video_work.changed_captures += 30;
  host.InterruptDevice();
  CHECK(!sample(0));
  r.streams["other"] = {};
  CHECK(!sample(30));
  r.streams.erase("other");
  CHECK(!sample(0));
  CHECK(sample(3));
  CHECK(rates(6220800).maximum == 3300000);
  host.LocalPath(true, "udp");
  CHECK(host.ReceiveFeedback("1,1,1,1000,0,0,0,0,0,0,0,0,0,0,0,0,1", true));
  r.rtt_ms = 10;
  r.time_ms += 1000;
  CHECK(!host.Sample(r, good));
  CHECK(!sample(30));  // Hidden viewer.
  CHECK_EQ(adaptive_video_fps.load(), 30);
  CHECK(!host.ReceiveFeedback(data, true));
  host.LocalPath(true, "udp");
  const std::string visible = "1,1,1,1000,1,0,0,0,0,0,0,0,0,0,0,0,1";
  CHECK(host.ReceiveFeedback(visible, false));
  CHECK_EQ(adaptive_video_fps.load(), 0);  // No quality negotiation.
  host.LocalPath(true, "udp");
  CHECK(host.ReceiveFeedback(visible, true));
  CHECK(rates(6220800).maximum == 5500000);
  r.rtt_ms = 10;
  r.time_ms += 1000;
  CHECK(!host.Sample(r, good));
  r.available_bps = 300000;
  CHECK(sample(30));
  CHECK(!sample(30));
  CHECK_EQ(host.tuning().scale_percent, 100);
  CHECK(!sample(30));
  CHECK_EQ(host.tuning().scale_percent, 50);
  CHECK_EQ(rates(2100000).maximum, 2100000);
  r.available_bps = 1700000;
  r.rtt_ms = 10;
  for (int i = 0; i < 12; ++i) {
    r.time_ms += 1000;
    video_work.changed_captures += 30;
    video_motion_frames += 20;
    CHECK(!host.Sample(r, good));
  }
  CHECK_EQ(host.tuning().scale_percent, 100);
  CHECK_EQ(rates(6220800).maximum, 2100000);  // No bitrate reset.

  // A WebRTC drop alone can starve the encoder. Require earlier capacity
  // on this route, real motion and a visible, negotiated viewer.
  host.LocalPath(true, "udp");
  CHECK(host.ReceiveFeedback(visible, true));
  CHECK_EQ(rates(6220800).maximum, 5500000);
  const VideoInterval sparse{1000, 18000, 1, 0, 18000, 0, 0, 0};
  auto estimate = [&](int bps) {
    r.time_ms += 1000;
    r.available_bps = bps;
    video_work.changed_captures += 30;
    video_motion_frames += 10;
    CHECK(!host.Sample(r, sparse));
  };
  for (int i = 0; i < 4; ++i) {
    estimate(350000);
  }
  CHECK(!host.low_rate());
  estimate(2500000);
  estimate(300000);
  estimate(300000);
  CHECK(!host.low_rate());
  estimate(300000);
  CHECK(host.low_rate());
  CHECK_EQ(rates(2100000).maximum, 2100000);
  CHECK_EQ(host.tuning().scale_percent, 50);
  CHECK(allow_h264_refinement.load());
  r.time_ms += 1000;
  video_work.captures = 1;
  CHECK(!host.Sample(r, sparse));
  CHECK(host.low_rate());
  r.time_ms += 1000;
  video_work.captures = 20;
  CHECK(!host.Sample(r, sparse));
  CHECK(!host.low_rate());
  CHECK(host.retain_idle_audio_limit());
  CHECK(allow_h264_refinement.load());
  auto quiet = [&] {
    r.time_ms += 1000;
    video_work.captures = 20;
    CHECK(!host.Sample(r, sparse));
  };
  for (int i = 0; i < 8; ++i) {
    quiet();
    CHECK(host.retain_idle_audio_limit());
  }
  quiet();
  CHECK(!host.retain_idle_audio_limit());
  estimate(300000);
  estimate(300000);
  estimate(300000);
  CHECK(host.low_rate());
  quiet();
  CHECK(!host.low_rate() && host.retain_idle_audio_limit());
  estimate(800000);
  CHECK(!host.retain_idle_audio_limit());
  estimate(2500000);
  CHECK(!allow_h264_refinement.load());
  estimate(1300000);
  CHECK(allow_h264_refinement.load());
  VideoInterval silent;
  silent.duration_ms = 1000;
  r.time_ms += 1000;
  CHECK(!host.Sample(r, silent));
  CHECK(allow_h264_refinement.load());
  r.time_ms += 1000;
  CHECK(!host.Sample(r, silent));
  CHECK(!allow_h264_refinement.load());
  estimate(1300000);
  silent.pli = 1;
  r.time_ms += 1000;
  CHECK(!host.Sample(r, silent));
  CHECK(!allow_h264_refinement.load());
  estimate(1300000);
  auto rebase = [&](int delay, int rtt) {
    ++r.encoded.generation;
    r.time_ms += delay;
    r.rtt_ms = rtt;
    CHECK(!host.Sample(r, std::nullopt));
    r.rtt_ms = 10;
    return allow_h264_refinement.load();
  };
  r.time_ms += 1000;
  CHECK(!host.Sample(r, std::nullopt));
  CHECK(!allow_h264_refinement.load());
  estimate(1300000);
  CHECK(rebase(1000, 29));
  CHECK(!rebase(1000, 10));
  estimate(1300000);
  CHECK(!rebase(1000, 30));
  estimate(1300000);
  CHECK(!rebase(1501, 10));
  estimate(1300000);
  CHECK(allow_h264_refinement.load());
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
    CHECK(!host.Sample(r, interval));
  };
  stopped(0, 10);
  CHECK(!host.limit_idle_audio());
  CHECK(!stop_key_deadline_ms.load());
  video_work.changed_captures = 1;
  video_work.quiet_tail = 7;
  stopped(4096, 300);
  CHECK(!host.limit_idle_audio() && !stop_key_deadline_ms.load());
  video_motion_frames += 4;  // Delayed encoder inputs, no new capture.
  stopped(4096, 300);
  auto deadline = stop_key_deadline_ms.load();
  CHECK(deadline > 0 && TakeStopKey(deadline - 10));
  CHECK(!TakeStopKey(deadline - 5));
  stop_key_deadline_ms.store(deadline);
  CHECK(!TakeStopKey(deadline));
  stop_key_deadline_ms.store(deadline);
  CHECK(TakeStopKey(deadline - kStopKeyLifetimeMs));
  CHECK(host.limit_idle_audio() && !host.low_rate());
  CHECK(!allow_h264_refinement.load());
  stopped(0, 10);
  CHECK(!allow_h264_refinement.load());
  CHECK(!stop_key_deadline_ms.load());
  stopped(0, 60);
  CHECK(!allow_h264_refinement.load());
  stopped(0, 59);
  CHECK(allow_h264_refinement.load());
  stopped(0, 10, 1);
  CHECK(!allow_h264_refinement.load());
  stopped(1, 10);
  CHECK(!allow_h264_refinement.load());
  for (int i = 0; i < 3; ++i) {
    stopped(0, 10);
    CHECK(host.limit_idle_audio() && allow_h264_refinement.load());
  }
  stopped(0, 10);
  CHECK(!host.limit_idle_audio() && !allow_h264_refinement.load());
  estimate(2500000);
  stopped(4096, 320, 1);
  CHECK(!stop_key_deadline_ms.load());
  estimate(2500000);
  video_work.changed_captures = 2;
  video_work.quiet_tail = 8;
  stopped(4096, 320);
  CHECK(stop_key_deadline_ms.load());
  CHECK(host.limit_idle_audio());
  host.LocalPath(true, "udp");
  CHECK(!stop_key_deadline_ms.load());
  CHECK(!host.limit_idle_audio());
  CHECK(!allow_h264_refinement.load());
  CHECK(!host.low_rate());
  r.streams.clear();
  r.rtt_ms = 10;
  host.LocalPath(false, "udp");
  CHECK(!host.active() && !host.tcp());
  host.Detach();
  CHECK(!HostVideo::Find(&a) && !measure_video_work.load());

  cli->AppendSwitch("wrd-video-size-table");
  HostVideo dynamic;
  dynamic.Attach(&a);
  CHECK(!dynamic.check_relay_config(false));
  CHECK(dynamic.check_relay_config(true));
  dynamic.Detach();
  cli->AppendSwitch("wrd-video-fixed-rate");
  HostVideo fixed;
  fixed.Attach(&b);
  CHECK(!fixed.check_relay_config(true));
  fixed.LocalPath(true, "udp");
  CHECK(fixed.Receive("2,2,0"));
  CHECK(!fixed.active());
  fixed.LocalPath(true, "tls");
  CHECK(fixed.active());
  for (int i = 1; i <= 8; ++i) {
    r.time_ms = i * 1000;
    video_motion_frames += 10;
    CHECK(!fixed.Sample(r, good));
    CHECK(fixed.Rates(true, "tls", 12000, 0, {}).maximum == 5500000);
  }
  fixed.Detach();
  HostVideo limited;
  limited.Attach(&a);
  limited.LocalPath(true, "tcp");
  CHECK(limited.Receive("1,2,2400000"));
  CHECK(limited.Rates(true, "tcp", 12000, 0, {}).maximum == 2400000);
  CHECK(limited.Rates(true, "tcp", 300, 0, {}).maximum == 300000);
  limited.Detach();
  puts(
      "PASS connection isolation, one-sided TCP, viewport round trip, "
      "feedback negotiation, route reset, fixed and explicit limits");
}
