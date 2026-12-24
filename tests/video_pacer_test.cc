// Exercise the checkout's WebRTC pacer without a socket, desktop or wall clock.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "remote_desktop/tests/h264_pacing_probe.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/field_trials_view.h"
#include "third_party/webrtc/modules/pacing/pacing_controller.h"
#include "third_party/webrtc/modules/rtp_rtcp/source/rtp_packet_to_send.h"
#include "third_party/webrtc/system_wrappers/include/clock.h"

namespace {
using namespace webrtc;

class Trials final : public FieldTrialsView {
 public:
  explicit Trials(bool enable) : enable_(enable) {}
  std::string Lookup(absl::string_view key) const override {
    return enable_ && key == "WebRTC-Pacer-KeyframeFlushing" ? "Enabled" : "";
  }

 private:
  const bool enable_;
};

template <typename Controller, typename Config = PacerConfig>
void SetRate(Controller& controller, Timestamp now, int kbps) {
  const auto rate = DataRate::KilobitsPerSec(kbps);
  if constexpr (requires(Config c) { controller.SetPacerConfig(c); }) {
    controller.SetPacerConfig(
        Config::Create(now, rate, DataRate::Zero(), TimeDelta::Millis(5)));
  } else {
    controller.SetPacingRates(rate, DataRate::Zero());
  }
}

class Sender final : public PacingController::PacketSender {
 public:
  void SendPacket(std::unique_ptr<RtpPacketToSend> packet,
                  const PacedPacketInfo&) override {
    EXPECT_TRUE(packet->time_in_send_queue());
    // Video timestamps identify frames. For audio and RTX we carry the
    // enqueue time in the timestamp field of the synthetic packet.
    const int enqueue_ms = packet->packet_type() == RtpPacketMediaType::kVideo
                               ? (packet->Timestamp() == 1 ? 0 : 1000)
                               : static_cast<int>(packet->Timestamp());
    // WebRTC accounts through its last queue update, which can precede
    // this send. Measure actual elapsed time independently.
    const int elapsed_ms = now_ms - enqueue_ms;
    EXPECT_LE(packet->time_in_send_queue()->ms(), elapsed_ms);
    elapsed_us += elapsed_ms * 1000;
    sent.AddPacket(*packet);
    if (packet->packet_type() == RtpPacketMediaType::kAudio) {
      audio_ms = now_ms;
    } else if (packet->packet_type() == RtpPacketMediaType::kRetransmission) {
      retry_ms = now_ms;
    } else if (packet->Timestamp() == 1) {
      ++old_packets;
      last_reference_ms = now_ms;
    } else if (first_new_ms < 0) {
      first_new_ms = now_ms;
      before_new = old_packets;
    }
  }
  std::vector<std::unique_ptr<RtpPacketToSend>> FetchFec() override {
    return {};
  }
  std::vector<std::unique_ptr<RtpPacketToSend>> GeneratePadding(
      DataSize) override {
    return {};
  }
  RtpPacketCounter sent;
  int now_ms = 0;
  int64_t elapsed_us = 0;
  int old_packets = 0;
  int last_reference_ms = -1;
  int before_new = 0;
  int first_new_ms = -1;
  int audio_ms = -1;
  int retry_ms = -1;
};

void Enqueue(PacingController& pacer, int frame, bool key, int count) {
  for (int i = 0; i < count; ++i) {
    auto packet = std::make_unique<RtpPacketToSend>(nullptr);
    packet->SetSsrc(1);
    packet->SetTimestamp(frame);
    packet->SetSequenceNumber(frame * 100 + i);
    packet->set_packet_type(RtpPacketMediaType::kVideo);
    packet->set_first_packet_of_frame(i == 0);
    packet->set_is_key_frame(key);
    EXPECT_TRUE(packet->SetPayloadSize(1000));
    pacer.EnqueuePacket(std::move(packet));
  }
}

void EnqueuePriority(PacingController& pacer, int ms, bool audio, int bytes) {
  auto packet = std::make_unique<RtpPacketToSend>(nullptr);
  packet->SetSsrc(audio ? 2 : 3);
  packet->SetTimestamp(ms);
  packet->SetSequenceNumber(ms);
  packet->set_packet_type(audio ? RtpPacketMediaType::kAudio
                                : RtpPacketMediaType::kVideo);
  if (!audio) {
    packet->set_packet_type(RtpPacketMediaType::kRetransmission);
    packet->set_retransmitted_sequence_number(100);
  }
  EXPECT_TRUE(packet->SetPayloadSize(bytes));
  pacer.EnqueuePacket(std::move(packet));
}

// Only the older checkout exposes the switch. Newer WebRTC always clears
// queued deltas at a replacement key, unless a key is already queued.
template <typename Config>
constexpr bool HasSwitch() {
  return requires(Config config) { config.keyframe_flushing; };
}

void CheckReplacement(bool enable,
                      bool old_key,
                      bool replace,
                      int before,
                      int after) {
  SimulatedClock clock(Timestamp::Seconds(10));
  Trials trials(enable);
  Sender sender;
  PacingController::Configuration config;
  config.send_burst_interval = TimeDelta::Millis(5);
  PacingController pacer(&clock, &sender, trials, config);
  SetRate(pacer, clock.CurrentTime(), before);
  Enqueue(pacer, 1, old_key, 96);
  const bool flush =
      replace && !old_key && (enable || !HasSwitch<decltype(config)>());
  int removed = 0;
  int sent_before = 0;
  int previous = 0;
  int64_t previous_delay = 0;
  int64_t previous_elapsed = 0;
  for (int ms = 1; ms <= 5000; ++ms) {
    clock.AdvanceTimeMilliseconds(1);
    sender.now_ms = ms;
    pacer.ProcessPackets();
    if (ms % 500 == 0) {
      const int packets = sender.sent.packets;
      const int64_t delay = sender.sent.total_packet_delay.us();
      const int queued = pacer.QueueSizePackets();
      const int64_t oldest =
          queued ? (clock.CurrentTime() - pacer.OldestPacketEnqueueTime()).ms()
                 : 0;
      EXPECT_EQ(packets + queued + removed, ms <= 1000 ? 96 : 132);
      EXPECT_GE(delay, previous_delay);
      if (packets == previous) {
        EXPECT_EQ(delay, previous_delay);
      }
      std::printf(
          "PACER opt=%d old_key=%d replace=%d before=%d after=%d ms=%d "
          "sent=%d delay_us=%lld elapsed_us=%lld queued=%d oldest_ms=%lld "
          "removed=%d\n",
          enable, old_key, replace, before, after, ms, packets - previous,
          static_cast<long long>(delay - previous_delay),
          static_cast<long long>(sender.elapsed_us - previous_elapsed), queued,
          static_cast<long long>(oldest), removed);
      previous = packets;
      previous_delay = delay;
      previous_elapsed = sender.elapsed_us;
    }
    if (ms == 1000) {
      sent_before = sender.old_packets;
      EXPECT_GT(sent_before, 0);
      EXPECT_LT(sent_before, 96);
      Enqueue(pacer, 2, replace, 36);
      removed = 132 - sent_before - static_cast<int>(pacer.QueueSizePackets());
      EXPECT_EQ(removed, flush ? 96 - sent_before : 0);
    }
    if (ms == 2000) {
      SetRate(pacer, clock.CurrentTime(), after);
    }
  }
  EXPECT_EQ(pacer.QueueSizePackets(), 0u);
  EXPECT_GT(sender.sent.total_packet_delay.us(), 0);
  EXPECT_EQ(sender.old_packets, flush ? sent_before : 96);
  EXPECT_EQ(sender.sent.payload_bytes, (132 - removed) * 1000u);
  EXPECT_EQ(sender.before_new, sender.old_packets);
}

// Exercise an isolated single-video queue with the checkout's real pacer.
// Change its rate only while the outstanding reference is at the front.
// Mixed traffic needs a per-packet hook before this could ship.
int Resume(int native_kbps, bool relax, bool mixed = false) {
  SimulatedClock clock(Timestamp::Seconds(10));
  Trials trials(true);
  Sender sender;
  PacingController::Configuration config;
  config.send_burst_interval = TimeDelta::Millis(5);
  PacingController pacer(&clock, &sender, trials, config);
  remote_desktop::test::H264PacingProbe probe(1, 1, 0);
  int rate = std::min(native_kbps, *probe.Ceiling(0, native_kbps));
  SetRate(pacer, clock.CurrentTime(), rate);
  Enqueue(pacer, 1, false, 96);
  for (int ms = 1; ms <= 4000; ++ms) {
    clock.AdvanceTimeMilliseconds(1);
    sender.now_ms = ms;
    if (ms == 1000) {
      EXPECT_LT(sender.old_packets, 96);
      if (relax) {
        probe.OnVideo(1, 2, false);
      }
      Enqueue(pacer, 2, false, 2);
      if (mixed) {
        probe.OnOtherTraffic();
        EnqueuePriority(pacer, ms, false, 1000);
        EnqueuePriority(pacer, ms, true, 160);
      }
    }
    const int next = std::min(
        native_kbps, probe.Ceiling(ms, native_kbps).value_or(native_kbps));
    if (rate != next) {
      rate = next;
      SetRate(pacer, clock.CurrentTime(), rate);
    }
    pacer.ProcessPackets();
    if (sender.old_packets == 96) {
      probe.OnMarker(1, 1);
    }
  }
  EXPECT_EQ(sender.before_new, 96);
  EXPECT_EQ(sender.sent.packets, mixed ? 100u : 98u);
  if (mixed) {
    EXPECT_GE(sender.audio_ms, 1000);
    EXPECT_GE(sender.retry_ms, sender.audio_ms);
    EXPECT_LT(sender.retry_ms, sender.first_new_ms);
    std::printf("MIXED pacing=%d audio_ms=%d retry_ms=%d\n", native_kbps,
                sender.audio_ms - 1000, sender.retry_ms - 1000);
  }
  EXPECT_EQ(pacer.QueueSizePackets(), 0u);
  EXPECT_EQ(rate, native_kbps);
  std::printf("RESUME pacing=%d relax=%d wait_ms=%d\n", native_kbps, relax,
              sender.first_new_ms - 1000);
  return sender.first_new_ms;
}

// Replay the measured 20 ms Opus cadence with the same priority in both
// runs. Only the pacer accounting changes. This is a test-only control.
int AudioTrain(int kbps, bool account) {
  SimulatedClock clock(Timestamp::Seconds(10));
  Trials trials(true);
  Sender sender;
  PacingController::Configuration config;
  config.send_burst_interval = TimeDelta::Millis(5);
  PacingController pacer(&clock, &sender, trials, config);
  pacer.SetAccountForAudioPackets(account);
  SetRate(pacer, clock.CurrentTime(), kbps);
  Enqueue(pacer, 1, false, 26);
  for (int ms = 1; ms <= 10000; ++ms) {
    clock.AdvanceTimeMilliseconds(1);
    sender.now_ms = ms;
    const bool audio = ms % 20 == 0;
    if (audio || ms == 205) {
      EnqueuePriority(pacer, ms, audio, audio ? 467 : 1000);
    }
    pacer.ProcessPackets();
    if (audio) {
      EXPECT_EQ(sender.audio_ms, ms);
    }
  }
  EXPECT_EQ(sender.old_packets, 26);
  EXPECT_EQ(sender.sent.packets, 527u);
  EXPECT_EQ(pacer.QueueSizePackets(), 0u);
  EXPECT_GE(sender.retry_ms, 205);
  EXPECT_LT(sender.retry_ms, sender.last_reference_ms);
  std::printf("AUDIO_TRAIN pacing=%d account=%d reference_ms=%d retry_ms=%d\n",
              kbps, account, sender.last_reference_ms, sender.retry_ms - 205);
  return sender.last_reference_ms;
}

TEST(VideoPacerTest, DynamicReview) {
  using Probe = remote_desktop::test::H264ResumeProbe;
  using State = Probe::State;
  auto start = [](int gap, std::optional<int> rtt) {
    Probe trial;
    for (int i = 7; i >= 0; --i) {
      trial.Feedback(2000 - i * gap);
    }
    trial.Resume(2000, rtt);
    return trial;
  };
  auto sample = Probe::Evidence{550, 24000, 2120, 300, 5000, false};
  for (const auto& trial : {start(0, 0), start(300, 10), start(5, 20),
                            start(60, std::nullopt), start(60, 501)}) {
    EXPECT_TRUE(trial.state() == State::kKeep);
  }
  auto fast = start(60, 5);
  EXPECT_EQ(fast.period_ms(), 60);
  EXPECT_EQ(fast.wait_ms(), 150);
  EXPECT_EQ(fast.age_ms(), 90);
  EXPECT_EQ(fast.Ceiling(2149, sample), 385);
  EXPECT_EQ(fast.Ceiling(2150, sample), 650);
  auto slow = start(100, 100);
  EXPECT_EQ(slow.wait_ms(), 325);
  EXPECT_EQ(slow.age_ms(), 225);
  EXPECT_EQ(slow.Ceiling(2180, sample), 385);
  EXPECT_EQ(slow.Ceiling(2325, sample), 650);

  // Measured TURN/TCP trace, shifted to resume at 2000. The ACK is
  // still fresh when delay growth alone forces a downgrade.
  auto relay = start(109, 147);
  EXPECT_EQ(relay.wait_ms(), 390);
  EXPECT_EQ(relay.Ceiling(2405, {575, 31358, 2162, 539, 12000, false}), 650);
  EXPECT_EQ(relay.Ceiling(2667, {575, 14705, 2460, 837, 46000, false}), 385);
  EXPECT_TRUE(relay.state() == State::kReverted);

  for (int cause = 0; cause < 4; ++cause) {
    auto trial = fast;
    auto worse = sample;
    if (cause == 0) {
      worse.growth_us = 20000;
    } else if (cause == 1) {
      worse.lost = true;
    } else if (cause == 2) {
      worse.last_sent = 2109;  // One ms past the freshness deadline.
    } else {
      worse.last_sent = 2201;
    }
    trial.Feedback(2190);
    trial.Resume(2200, 300);
    EXPECT_EQ(trial.age_ms(), 90);
    EXPECT_EQ(trial.Ceiling(2200, worse), 385);
    EXPECT_TRUE(trial.state() == State::kReverted);
    EXPECT_EQ(trial.Ceiling(2201, sample), 385);
  }
  for (int cause = 0; cause < 4; ++cause) {
    auto trial = start(60, 5);
    auto shortfall = sample;
    if (cause == 0) {
      shortfall.remaining = 15999;
    } else if (cause == 1) {
      shortfall.prior_kbps = 499;
    } else if (cause == 2) {
      shortfall.span_ms = 99;
    } else {
      shortfall.last_sent = 2059;
    }
    EXPECT_EQ(trial.Ceiling(2150, shortfall), 385);
    EXPECT_TRUE(trial.state() == State::kKeep);
    EXPECT_EQ(trial.Ceiling(2151, sample), 385);
  }

  Probe irregular;
  for (int t : {100, 160, 219, 280, 280, 270, 340, 470, 520, 580}) {
    irregular.Feedback(t);
  }
  irregular.Resume(581, 0);
  EXPECT_EQ(irregular.period_ms(), 60);
  Probe recent;
  for (int t = 0; t <= 900; t += 50) {
    recent.Feedback(t);
  }
  auto stale = recent;
  stale.Resume(1001, 0);
  EXPECT_TRUE(stale.state() == State::kKeep);
  recent.Feedback(1200);
  auto reset = recent;
  reset.Resume(1201, 0);
  EXPECT_TRUE(reset.state() == State::kKeep);
  for (int t = 1300; t <= 1900; t += 100) {
    recent.Feedback(t);
  }
  recent.Resume(2000, 0);
  EXPECT_EQ(recent.period_ms(), 100);
  auto expired = start(60, 5);
  EXPECT_EQ(expired.Ceiling(1999, sample), 385);
  EXPECT_TRUE(expired.state() == State::kKeep);
  sample.last_sent = 2120;
  sample.growth_us = 19999;
  sample.remaining = 1000;
  EXPECT_EQ(fast.Ceiling(2210, sample), 650);
  EXPECT_EQ(fast.Ceiling(2211, sample), 385);
}

TEST(VideoPacerTest, ResumeRetry) {
  using Probe = remote_desktop::test::H264ResumeProbe;
  using Retry = remote_desktop::test::H264ResumeRetry;
  // Measured RTP charges. The first pair permitted 480 kbit/s.
  // Both traces below also delivered near 360 kbit/s at the lower rate.
  const Retry::Window high{6726, 98, 97, 2632, 0, 118};
  const Retry::Window recent{6711, 148, 148, 4386, 0, 196};
  EXPECT_EQ(Retry::Available(high, recent, 800), 548);
  EXPECT_EQ(Retry::Available({5604, 84, 76, 1757, 0, 100},
                             {4484, 99, 111, 3947, 0, 171}, 800),
            489);
  EXPECT_EQ(Retry::Available({5605, 89, 89, 2193, 0, 103},
                             {6726, 148, 148, 4824, 0, 221}, 800),
            499);
  // The video-only rate is capped by what was actually delivered. Do not
  // spend a transient drop in audio traffic as additional headroom.
  auto quiet = recent;
  quiet.audio = 0;
  EXPECT_EQ(Retry::Available(high, quiet, 800), 549);
  EXPECT_EQ(Retry::Available(high, recent, 650), 470);
  EXPECT_EQ(Retry::Available(high, {}, 800), 0);
  auto short_burst = high;
  short_burst.sent_ms = 59;
  EXPECT_EQ(Retry::Available(short_burst, recent, 800), 0);
  auto delayed = recent;
  delayed.arrival_ms = 180;
  EXPECT_EQ(Retry::Available(high, delayed, 800), 0);
  auto rtx = recent;
  rtx.retry = 1300;
  EXPECT_LT(Retry::Available(high, rtx, 800), 500);
  auto audio = recent;
  audio.audio += rtx.retry;
  EXPECT_EQ(Retry::Available(high, rtx, 800),
            Retry::Available(high, audio, 800));

  auto packet = Probe::Evidence{550, 24000, 850, 300, 12000, false};
  Retry trial;
  EXPECT_EQ(trial.Ceiling(1000, 1000, 63, 114, packet, high, {}, 800), 385);
  packet.last_sent = 1062;
  EXPECT_EQ(trial.Ceiling(1130, 1000, 63, 114, packet, high, {}, 800), 385);
  packet.last_sent = 1148;
  auto check = [&](Retry& gate, const Retry::Window& window) {
    return gate.Ceiling(1196, 1000, 63, 114, packet, high, window, 800);
  };
  Retry fresh;
  EXPECT_EQ(check(fresh, recent), 385);
  auto busy = trial;
  EXPECT_EQ(check(busy, rtx), 385);
  EXPECT_EQ(check(busy, recent), 385);
  auto tail = trial;
  packet.remaining = 15999;
  EXPECT_EQ(check(tail, recent), 385);
  packet.remaining = 16000;
  EXPECT_EQ(check(tail, recent), 385);
  for (bool loss : {false, true}) {
    auto gate = trial;
    auto risk = packet;
    risk.lost = loss;
    risk.growth_us = loss ? 0 : 20000;
    EXPECT_EQ(gate.Ceiling(1196, 1000, 63, 114, risk, high, recent, 800), 385);
    EXPECT_EQ(check(gate, recent), 385);
  }
  EXPECT_EQ(check(trial, recent), 480);
  auto lost = trial;
  auto loss = packet;
  loss.lost = true;
  EXPECT_EQ(lost.Ceiling(1200, 1000, 63, 114, loss, high, recent, 800), 385);
  EXPECT_EQ(lost.Ceiling(1201, 1000, 63, 114, packet, high, recent, 800), 385);
  EXPECT_EQ(trial.Ceiling(1262, 1000, 63, 114, packet, high, recent, 800), 480);
  EXPECT_EQ(trial.Ceiling(1263, 1000, 63, 114, packet, high, recent, 800), 385);
  packet.last_sent = 1264;
  EXPECT_EQ(trial.Ceiling(1265, 1000, 63, 114, packet, high, recent, 800), 385);
}

TEST(VideoPacerTest, WindowRetry) {
  using Gate = remote_desktop::test::H264WindowRetry;
  using State = Gate::State;
  const Gate::Window boost{6726, 98, 97, 2632, 0, 118};
  const Gate::Sample start{{}, 4400, 0, false};
  const Gate::Sample first{{3500, 80, 79, 3070, 2302, 150}, 1120, 1070, true};
  const Gate::Sample both{{7060, 160, 159, 5000, 2302, 230}, 2240, 1070, false};
  auto feed = [&](Gate& gate, const Gate::Sample& s, int64_t latest) {
    return gate.Ceiling(1000 + s.cumulative.elapsed_ms, 63, 114,
                        {550, 23000, latest, 510, 13000, false}, boost, s, 800);
  };

  Gate fresh;
  EXPECT_EQ(feed(fresh, start, 900), 385);
  EXPECT_TRUE(fresh.state() == State::kClosed);

  Gate gate;
  EXPECT_EQ(feed(gate, start, 850), 385);
  EXPECT_EQ(feed(gate, first, 1080), 385);
  EXPECT_TRUE(gate.state() == State::kSecond);
  // The first burst has been acknowledged. Its full-window debit would
  // otherwise hide the recovery. One outstanding packet of jitter is OK.
  EXPECT_LT(remote_desktop::test::H264ResumeRetry::Available(
                boost, both.cumulative, 800),
            500);
  auto pass = gate;
  EXPECT_EQ(feed(pass, both, 1160), 480);
  EXPECT_TRUE(pass.state() == State::kBoost);
  auto expired = pass;
  auto resumed = both;
  resumed.cumulative.elapsed_ms += 20;
  EXPECT_EQ(feed(expired, resumed, 1135), 385);
  EXPECT_TRUE(expired.state() == State::kClosed);
  resumed.cumulative.retry += 1151;
  resumed.last_rtx_ms = 1240;
  EXPECT_EQ(feed(pass, resumed, 1180), 385);
  EXPECT_TRUE(pass.state() == State::kClosed);

  auto reject = [&](Gate::Sample sample) {
    auto probe = gate;
    EXPECT_EQ(feed(probe, sample, 1160), 385);
    EXPECT_TRUE(probe.state() == State::kClosed);
    EXPECT_EQ(feed(probe, both, 1160), 385);
  };
  auto quiet = gate;
  auto risk = both;
  risk.last_rtx_ms = 1130;
  EXPECT_EQ(feed(quiet, risk, 1160), 480);
  risk = both;
  risk.outstanding = first.outstanding + 1201;
  reject(risk);
  risk = both;
  risk.pending_rtx = true;
  reject(risk);
  risk = both;
  risk.last_rtx_ms = 1131;
  reject(risk);
  risk = both;
  risk.cumulative.retry += 1151;
  reject(risk);
  risk = both;
  risk.cumulative.audio += 2400;
  reject(risk);
  risk = both;
  risk.cumulative.arrival_ms += 10;
  reject(risk);
  risk = both;
  risk.cumulative.payload = first.cumulative.payload - 1;
  reject(risk);
  // A small decline alone can pass, but not with another packet in flight.
  risk = both;
  risk.cumulative.payload = 6990;
  reject(risk);
  risk.outstanding = first.outstanding;
  auto steady = gate;
  EXPECT_EQ(feed(steady, risk, 1160), 480);

  auto falling = first;
  falling.cumulative.payload = 3700;
  Gate slowing;
  EXPECT_EQ(feed(slowing, start, 850), 385);
  EXPECT_EQ(feed(slowing, falling, 1080), 385);
  risk.cumulative.payload = 7220;
  EXPECT_EQ(feed(slowing, risk, 1160), 385);
  EXPECT_TRUE(slowing.state() == State::kClosed);
}

TEST(VideoPacerTest, WindowSpan) {
  using Gate = remote_desktop::test::H264WindowRetry;
  using State = Gate::State;
  const Gate::Window boost{6726, 98, 97, 2632, 0, 118};
  const Gate::Sample start{{}, 4400, 0, false};
  const Gate::Sample first{{3500, 80, 82, 3070, 0, 150}, 2240, 0, false, 2000};
  auto feed = [&](Gate& gate, const Gate::Sample& s, int64_t latest) {
    return gate.Ceiling(1000 + s.cumulative.elapsed_ms, 63, 114,
                        {550, 23000, latest, 510, 13000, false}, boost, s, 800);
  };
  Gate baseline;
  Gate strict(Gate::SpanPolicy::kNoExpansion);
  for (Gate* gate : {&baseline, &strict}) {
    EXPECT_EQ(feed(*gate, start, 850), 385);
    EXPECT_EQ(feed(*gate, first, 1080), 385);
    EXPECT_TRUE(gate->state() == State::kSecond);
  }

  // The second window is faster and outstanding bytes decreased, but
  // arrival is still 1 ms behind over the two windows combined.
  Gate::Sample both{{7060, 160, 161, 5000, 0, 230}, 1120, 0, false, 1000};
  EXPECT_EQ(feed(baseline, both, 1160), 480);
  auto denied = strict;
  EXPECT_EQ(feed(denied, both, 1160), 385);
  EXPECT_TRUE(denied.state() == State::kClosed);

  // Use the raw difference, even when the integer spans agree.
  both.cumulative.arrival_ms = 160;
  both.span_delta_us = 250;
  auto rounded = strict;
  EXPECT_EQ(feed(rounded, both, 1160), 385);
  EXPECT_TRUE(rounded.state() == State::kClosed);
  both.span_delta_us.reset();
  auto missing = strict;
  EXPECT_EQ(feed(missing, both, 1160), 385);
  EXPECT_TRUE(missing.state() == State::kClosed);

  both.span_delta_us = 0;
  auto equal = strict;
  EXPECT_EQ(feed(equal, both, 1160), 480);
  both.cumulative.arrival_ms = 159;
  both.span_delta_us = -1000;
  auto recovered = strict;
  EXPECT_EQ(feed(recovered, both, 1160), 480);
  EXPECT_EQ(feed(denied, both, 1160), 385);

  // The span test is a one-time admission check. Keep the existing guards
  // on every subsequent packet, including the latch on fresh RTX.
  both.cumulative.elapsed_ms += 20;
  both.cumulative.sent_ms += 20;
  both.cumulative.arrival_ms += 23;
  both.span_delta_us = 2000;
  EXPECT_EQ(feed(recovered, both, 1180), 480);
  both.cumulative.elapsed_ms += 20;
  both.cumulative.retry = 1151;
  both.last_rtx_ms = 1260;
  both.pending_rtx = true;
  EXPECT_EQ(feed(recovered, both, 1180), 385);
  EXPECT_TRUE(recovered.state() == State::kClosed);
}

TEST(VideoPacerTest, WindowMedian) {
  using Gate = remote_desktop::test::H264WindowRetry;
  using State = Gate::State;
  // Ignore a single extreme packet at either end. Never overlap triples.
  const std::array<int64_t, 7> jitter{0,    -12000, 2000, 13000,
                                      1000, 9000,   -1000};
  EXPECT_EQ(Gate::MedianDelta(jitter).value(), 1000);
  const std::array<int64_t, 6> falling{0, 8000, 9000, 3000, 4000, 15000};
  EXPECT_EQ(Gate::MedianDelta(falling).value(), -4000);
  EXPECT_TRUE(!Gate::MedianDelta(std::span(falling).first<5>()));

  const Gate::Window boost{6726, 98, 97, 2632, 0, 118};
  const Gate::Sample start{{}, 4400, 0, false};
  const Gate::Sample first{{3500, 80, 80, 3070, 0, 150}, 2240, 0, false};
  Gate::Sample both{{7060, 160, 160, 5000, 0, 230}, 1120, 0, false, 0};
  auto feed = [&](Gate& gate, const Gate::Sample& s, int64_t latest,
                  int64_t peak) {
    return gate.Ceiling(1000 + s.cumulative.elapsed_ms, 63, 114,
                        {550, 23000, latest, 510, peak, false}, boost, s, 800);
  };
  Gate gate(Gate::SpanPolicy::kMedianWithReserve);
  EXPECT_EQ(feed(gate, start, 850, 10000), 385);
  EXPECT_EQ(feed(gate, first, 1080, 10000), 385);
  EXPECT_TRUE(gate.state() == State::kSecond);
  auto check = [&](std::optional<int64_t> median, int64_t peak, bool pass) {
    auto trial = gate;
    both.median_delta_us = median;
    EXPECT_EQ(feed(trial, both, 1160, peak), pass ? 480 : 385);
    EXPECT_TRUE(trial.state() == (pass ? State::kBoost : State::kClosed));
    return trial;
  };
  check(std::nullopt, 10000, false);
  both.pending_rtx = true;
  check(-4000, 10000, false);
  both.pending_rtx = false;
  check(1001, 10000, false);
  check(1000, 14001, false);
  check(0, 15000, true);
  // A late endpoint need not move the median. The reserve still applies.
  both.cumulative.arrival_ms = 162;
  both.span_delta_us = 2000;
  check(-4000, 15000, true);
  check(-4000, 15001, false);
  both.cumulative.arrival_ms = 160;
  both.span_delta_us = 0;
  auto denied = check(0, 15001, false);
  auto active = check(1000, 14000, true);
  // Only check the reserve at admission. The original hard stop stays live.
  both.cumulative.elapsed_ms += 20;
  both.median_delta_us = -4000;
  EXPECT_EQ(feed(denied, both, 1160, 15001), 385);
  EXPECT_EQ(feed(active, both, 1160, 19000), 480);
  both.cumulative.elapsed_ms += 20;
  EXPECT_EQ(feed(active, both, 1160, 20000), 385);
  EXPECT_TRUE(active.state() == State::kClosed);
}

TEST(VideoPacerTest, WindowRelease) {
  using Gate = remote_desktop::test::H264WindowRetry;
  using State = Gate::State;
  const Gate::Window boost{6726, 98, 97, 2632, 0, 118};
  const Gate::Sample first{{3500, 80, 80, 3070, 0, 150}, 2240, 0, false};
  Gate::Sample both{
      {7060, 160, 160, 5000, 0, 230}, 1120, 0, false, 0, 0, 15000};
  auto feed = [&](Gate& gate, const Gate::Sample& s, int64_t latest,
                  int64_t peak) {
    return gate.Ceiling(1000 + s.cumulative.elapsed_ms, 63, 114,
                        {550, 23000, latest, 510, peak, false}, boost, s, 800);
  };
  auto prepare = [&](int64_t peak) {
    Gate gate(Gate::SpanPolicy::kReleaseRecovered);
    EXPECT_EQ(feed(gate, {{}, 4400, 0, false}, 850, 10000), 385);
    EXPECT_EQ(feed(gate, first, 1080, peak), 385);
    EXPECT_TRUE(gate.state() == State::kSecond);
    return gate;
  };
  auto gate = prepare(19999);
  auto deny = [&](Gate trial, int64_t peak, int64_t latest = 1160) {
    EXPECT_EQ(feed(trial, both, latest, peak), 385);
    EXPECT_TRUE(trial.state() == State::kClosed);
  };
  // The waiver cannot override a new peak, stale feedback or RTX.
  deny(prepare(19998), 19999);
  deny(gate, 19999, 1115);
  both.pending_rtx = true;
  deny(gate, 19999);
  both.pending_rtx = false;
  both.median_delta_us = 1;
  deny(gate, 19999);
  both.median_delta_us = std::nullopt;
  deny(gate, 19999);
  both.median_delta_us = 0;
  both.recent_peak_us = std::nullopt;
  deny(gate, 19999);
  both.recent_peak_us = -1;
  deny(gate, 19999);
  both.recent_peak_us = 15001;
  deny(gate, 19999);

  // Full reserve still works without a waiver, even on a rising peak.
  auto ordinary = prepare(12000);
  both.median_delta_us = 1000;
  both.recent_peak_us = 14000;
  EXPECT_EQ(feed(ordinary, both, 1160, 14000), 480);
  deny(prepare(12000), 14001);
  both.median_delta_us = 0;
  both.recent_peak_us = 15000;
  deny(gate, 20000);
  EXPECT_EQ(feed(gate, both, 1160, 19999), 480);
  // Tail recovery never resets the frame peak. A hard stop is permanent.
  both.cumulative.elapsed_ms += 20;
  both.recent_peak_us = 19000;
  EXPECT_EQ(feed(gate, both, 1180, 19999), 480);
  both.cumulative.elapsed_ms += 20;
  both.recent_peak_us = 0;
  EXPECT_EQ(feed(gate, both, 1200, 20000), 385);
  EXPECT_TRUE(gate.state() == State::kClosed);
  both.cumulative.elapsed_ms += 20;
  EXPECT_EQ(feed(gate, both, 1220, 12000), 385);
}

TEST(VideoPacerTest, DequeueReview) {
  using Review = remote_desktop::test::H264DequeueReview;
  using Result = Review::Result;
  using State = Review::State;
  using Evidence = remote_desktop::test::H264ResumeProbe::Evidence;
  const Review::Window boost{6726, 98, 97, 2632, 0, 118};
  const Review::Sample entry{
      {7060, 160, 160, 5000, 0, 230}, 2200, 0, false, 0, 0, 15000};
  const Review::Sample stale{
      {9260, 210, 210, 6500, 0, 330}, 5500, 0, false, 0, 0, 15000};
  const Review::Sample fresh{
      {12560, 270, 270, 7000, 0, 355}, 3400, 0, false, 0, 0, 15000};
  const Evidence expiry{550, 17100, 1210, 500, 19000, false};
  const Evidence next{550, 16000, 1270, 560, 19000, false};
  Review active;
  EXPECT_TRUE(active.Observe(State::kBoost, 1230, 63, 114,
                             {550, 22600, 1160, 450, 19000, false}, boost,
                             entry, 800) == Result::kNone);
  auto close = [&](Review& r, int64_t now, Evidence e, Review::Sample sample,
                   int shared = 800) {
    return r.Observe(State::kClosed, now, 63, 114, e, boost, sample, shared);
  };
  Review never_boosted;
  EXPECT_TRUE(close(never_boosted, 1330, expiry, stale) == Result::kNone);
  auto pending = active;
  EXPECT_TRUE(close(pending, 1330, expiry, stale) == Result::kWaiting);
  auto check = [&](Evidence e, Review::Sample s, Result expected,
                   int shared = 800) {
    auto trial = pending;
    EXPECT_TRUE(close(trial, 1355, e, s, shared) == expected);
    // A better report later in the same frame cannot retry the decision.
    EXPECT_TRUE(close(trial, 1356, next, fresh) == Result::kNone);
  };
  check(next, fresh, Result::kCandidate);
  check(expiry, stale, Result::kRejected);
  auto e = next;
  e.remaining = 15999;
  check(e, fresh, Result::kRejected);
  e = next;
  e.lost = true;
  check(e, fresh, Result::kRejected);
  for (int peak : {18999, 19001, 20000}) {
    e = next;
    e.growth_us = peak;
    check(e, fresh, Result::kRejected);
  }
  auto s = fresh;
  s.recent_peak_us = 15001;
  check(next, s, Result::kRejected);
  s.recent_peak_us.reset();
  check(next, s, Result::kRejected);
  s = fresh;
  s.median_delta_us = 1;
  check(next, s, Result::kRejected);
  s = fresh;
  s.cumulative.payload = stale.cumulative.payload;
  check(next, s, Result::kRejected);
  s = fresh;
  s.outstanding++;
  check(next, s, Result::kRejected);
  s = fresh;
  s.cumulative.retry++;
  check(next, s, Result::kRejected);
  s = fresh;
  s.pending_rtx = true;
  check(next, s, Result::kRejected);
  check(next, fresh, Result::kRejected, 499);
  s = fresh;
  s.cumulative.audio = 25000;
  check(next, s, Result::kRejected);
  s = fresh;
  s.cumulative.arrival_ms = 287;
  check(next, s, Result::kRejected);

  auto late = fresh;
  late.cumulative.elapsed_ms = 394;
  EXPECT_TRUE(close(pending, 1394, next, late) == Result::kRejected);
  for (int excess : {0, 1, 20, 21}) {
    auto trial = active;
    auto old = expiry;
    old.last_sent = 1330 - 114 - excess;
    EXPECT_TRUE(
        close(trial, 1330, old, stale) ==
        (excess == 1 || excess == 20 ? Result::kWaiting : Result::kRejected));
  }
}

TEST(VideoPacerTest, BoostWindow) {
  using Phase = remote_desktop::test::H264BoostWindow;
  using Review = remote_desktop::test::H264DequeueReview;
  using State = Review::State;
  using Result = Review::Result;
  // The expiry packet and its ACK belong to the 385 phase. They must
  // affect the whole-frame outstanding count but never enter this list.
  const std::array<Phase::Packet, 4> packets{{
      {500, Phase::Ack{1260000, 9000000, 1341}},
      {1100, Phase::Ack{1280000, 9020000, 1341}},
      {1100, Phase::Ack{1300000, 9040000, 1341}},
      {1200, std::nullopt},
  }};
  auto measure = [](std::span<const Phase::Packet> input) {
    return Phase::Measure(input, 1355, 64, 115, 1210);
  };
  auto phase = measure(packets);
  ASSERT_TRUE(phase);
  EXPECT_EQ(phase->kbps, 440);
  EXPECT_EQ(phase->sent_us, 40000);
  EXPECT_EQ(phase->pending, 1200);
  EXPECT_EQ(phase->age_margin_ms, 10);
  EXPECT_TRUE(!measure(std::span(packets).first<2>()));
  auto bad = packets;
  bad[1].ack.reset();
  EXPECT_TRUE(!measure(bad));
  bad = packets;
  bad[2].ack->sent_us = bad[1].ack->sent_us;
  EXPECT_TRUE(!measure(bad));
  bad = packets;
  bad[2].ack->received_us = bad[1].ack->received_us - 1;
  EXPECT_TRUE(!measure(bad));
  bad = packets;
  bad[2].ack->feedback_ms = 1356;
  EXPECT_TRUE(!measure(bad));
  EXPECT_TRUE(!Phase::Measure(packets, 1405, 64, 115, 1210));
  EXPECT_TRUE(!Phase::Measure(packets, 1355, 64, 115, 1300));

  const Review::Window boost{6726, 98, 97, 2632, 0, 118};
  Review review(Review::Measurement::kBoostOnly);
  EXPECT_TRUE(review.Observe(State::kBoost, 1230, 64, 115,
                             {550, 22600, 1160, 450, 11000, false}, boost,
                             {{7060, 160, 160, 5000, 0, 230}, 2200, 0, false},
                             800) == Result::kNone);
  EXPECT_TRUE(review.Observe(State::kClosed, 1330, 64, 115,
                             {550, 17100, 1210, 500, 11000, false}, boost,
                             {{9260, 210, 210, 6500, 0, 330}, 5500, 0, false},
                             800) == Result::kWaiting);
  auto check = [&](std::span<const Phase::Packet> input, int outstanding,
                   Result expected, int shared = 800, int payload = 13660) {
    auto trial = review;
    const Review::Sample fresh{
        {payload, 300, 300, 7000, 0, 355}, outstanding, 0, false, 0, 0, 10000};
    auto decide = [&]() {
      return trial.Observe(State::kClosed, 1355, 64, 115,
                           {550, 16000, 1300, 590, 11000, false}, boost, fresh,
                           shared, input);
    };
    EXPECT_TRUE(decide() == expected);
    EXPECT_TRUE(decide() == Result::kNone);
  };
  check(packets, 2400, Result::kCandidate);
  // A slow pre-boost interval cannot dilute the measured 440 kbit/s.
  // The shared limit must still cover 500 plus 158 kbit/s of audio.
  check(packets, 2400, Result::kCandidate, 658, 11500);
  check(packets, 2400, Result::kRejected, 657, 11500);
  check({}, 2400, Result::kRejected);
  check(packets, 1199, Result::kRejected);
  check(packets, 2401, Result::kRejected);
  bad = packets;
  bad[3].bytes++;
  check(bad, 2400, Result::kRejected);
  bad = packets;
  bad[2].ack->feedback_ms++;
  phase = measure(bad);
  ASSERT_TRUE(phase);
  EXPECT_EQ(phase->age_margin_ms, 9);
  check(bad, 2400, Result::kRejected);
  bad = packets;
  bad[0].ack->sent_us++;
  check(bad, 2400, Result::kRejected);
  // The slower receiver span limits throughput, before any ms rounding.
  bad = packets;
  bad[2].ack->received_us = 9050720;
  phase = measure(bad);
  ASSERT_TRUE(phase);
  EXPECT_EQ(phase->kbps, 347);
  check(bad, 2400, Result::kCandidate);
  bad[2].ack->received_us = 9050721;
  phase = measure(bad);
  ASSERT_TRUE(phase);
  EXPECT_EQ(phase->kbps, 346);
  check(bad, 2400, Result::kRejected);
}

TEST(VideoPacerTest, BoostAllowance) {
  using Rule = remote_desktop::test::H264BoostAllowance;
  using Policy = Rule::Policy;
  using Stop = Rule::Stop;
  using Sample = remote_desktop::test::H264WindowRetry::Sample;
  const remote_desktop::test::H264ResumeRetry::Window boost{6726, 98, 97,
                                                            2632, 0,  118};
  Sample sample{{13660, 300, 300, 7000, 0, 355}, 1107, 0, false};
  remote_desktop::test::H264ResumeProbe::Evidence e{550, 18000, 960,
                                                    590, 11000, false};
  auto send = [&](Rule& rule, int now, int batch = 995, int bytes = 1107,
                  int shared = 800) {
    return rule.Ceiling(now, batch, bytes, e, boost, sample, shared);
  };
  // At 1000 the age deadline is 1080 and feedback is due at 1055.
  Rule age(Policy::kAgeOnly, 60, 120);
  Rule due(Policy::kFeedbackDue, 60, 120);
  Rule early(Policy::kLookAhead, 60, 120);
  for (Rule* r : {&age, &due, &early}) {
    EXPECT_EQ(send(*r, 1000), 480);
    EXPECT_EQ(r->credits(), 3);
    EXPECT_EQ(send(*r, 1020), 480);
  }
  EXPECT_EQ(send(early, 1040), 385);
  EXPECT_TRUE(early.stop() == Stop::kDue);
  EXPECT_EQ(send(due, 1040), 480);
  EXPECT_EQ(send(due, 1055), 385);
  EXPECT_TRUE(due.stop() == Stop::kDue);
  EXPECT_EQ(send(age, 1040), 480);
  EXPECT_EQ(send(age, 1060), 480);
  EXPECT_EQ(age.credits(), 0);
  EXPECT_EQ(send(age, 1061), 385);
  EXPECT_TRUE(age.stop() == Stop::kAge);

  Rule boundary(Policy::kLookAhead, 60, 120);
  EXPECT_EQ(send(boundary, 1000), 480);
  auto across = boundary;
  EXPECT_EQ(send(boundary, 1035), 480);
  EXPECT_EQ(send(across, 1036), 385);
  EXPECT_TRUE(across.stop() == Stop::kDue);

  // Even when the pacer wakes early, the fifth packet must wait for
  // progress. There is still time for another interval on the clock.
  Rule burst(Policy::kAgeOnly, 60, 120);
  for (int t : {1000, 1015, 1030, 1045}) {
    EXPECT_EQ(send(burst, t), 480);
  }
  EXPECT_EQ(send(burst, 1060), 385);
  EXPECT_TRUE(burst.stop() == Stop::kAge);

  Rule initial(Policy::kFeedbackDue, 60, 120);
  EXPECT_EQ(send(initial, 1000), 480);
  auto attempt = initial;
  EXPECT_EQ(send(attempt, 1001), 480);
  EXPECT_EQ(attempt.credits(), 2);
  EXPECT_EQ(send(attempt, 1041), 480);
  EXPECT_EQ(attempt.credits(), 0);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1010, 995, 1201), 480);
  EXPECT_EQ(attempt.credits(), 2);
  EXPECT_EQ(send(attempt, 1039, 995, 1201), 480);
  EXPECT_EQ(attempt.credits(), 0);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1020, 1010), 385);
  EXPECT_TRUE(attempt.stop() == Stop::kInvalid);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1000), 385);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1020, 995, 1107, 657), 385);
  EXPECT_TRUE(attempt.stop() == Stop::kBudget);
  sample.outstanding = 4893;
  attempt = initial;
  EXPECT_EQ(send(attempt, 1020), 480);
  sample.outstanding++;
  EXPECT_EQ(send(attempt, 1040), 385);
  EXPECT_TRUE(attempt.stop() == Stop::kBudget);
  sample.outstanding = 1107;

  // A new positive batch at the deadline refreshes the allowance. A
  // batch just one ms late cannot hide the timeout between dequeues.
  e.last_sent = 1010;
  attempt = initial;
  EXPECT_EQ(send(attempt, 1060, 1055), 480);
  EXPECT_EQ(attempt.credits(), 2);
  EXPECT_EQ(send(due, 1060, 1055), 385);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1060, 1056), 385);
  EXPECT_TRUE(attempt.stop() == Stop::kDue);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1085, 1081), 385);
  EXPECT_TRUE(attempt.stop() == Stop::kAge);
  attempt = initial;
  EXPECT_EQ(send(attempt, 1060, 1061), 385);
  EXPECT_TRUE(attempt.stop() == Stop::kInvalid);
  e.last_sent = 960;
  for (int change = 0; change < 4; ++change) {
    attempt = initial;
    e.lost = change == 0;
    e.growth_us = change == 1 ? 20000 : 11000;
    sample.pending_rtx = change == 2;
    sample.cumulative.retry = change == 3 ? 1 : 0;
    EXPECT_EQ(send(attempt, 1020), 385);
    EXPECT_TRUE(attempt.stop() == Stop::kRisk);
    EXPECT_EQ(send(attempt, 1040), 385);
  }
}

TEST(VideoPacerTest, ConditionalBoost) {
  using Rule = remote_desktop::test::H264BoostAllowance;
  using Stop = Rule::Stop;
  using Policy = Rule::Policy;
  remote_desktop::test::H264BoostIntervals intervals;
  intervals.Sent(100, 1201, true);
  intervals.Sent(125, 1107, false);  // 25 - ceil(1201/60) = 4.
  intervals.Sent(180, 1107, true);   // Slower interval must not contribute.
  intervals.Sent(199, 1107, true);
  EXPECT_TRUE(!intervals.JitterMs());
  intervals.Sent(221, 1107, true);
  EXPECT_TRUE(intervals.JitterMs() == 4);
  intervals.Sent(241, 1107, true);
  EXPECT_TRUE(intervals.JitterMs() == 2);
  intervals.Sent(241, 1107, true);
  EXPECT_TRUE(!intervals.JitterMs());

  const remote_desktop::test::H264ResumeRetry::Window boost{6726, 98, 97,
                                                            2632, 0,  118};
  remote_desktop::test::H264WindowRetry::Sample sample{
      {13660, 300, 300, 7000, 0, 355}, 1100, 0, false};
  remote_desktop::test::H264ResumeProbe::Evidence e{550, 18000, 960,
                                                    590, 12999, false};
  auto send = [&](Rule& rule, int now, std::optional<int64_t> jitter,
                  int batch = 995) {
    return rule.Ceiling(now, batch, 1200, e, boost, sample, 800, jitter);
  };
  Rule initial(Policy::kConditional, 60, 120);
  auto test = initial;
  EXPECT_EQ(send(test, 1000, std::nullopt), 385);
  EXPECT_TRUE(test.stop() == Stop::kInvalid);
  EXPECT_EQ(send(initial, 1000, 2), 480);
  // At 1040 the next feedback is expected in 15 ms. Project a 5 ms
  // overrun plus 2 ms jitter, leaving exactly 1 us below the hard limit.
  sample.outstanding = 3500;
  test = initial;
  EXPECT_EQ(send(test, 1040, 2), 480);
  EXPECT_EQ(send(test, 1041, 2), 385);
  EXPECT_TRUE(test.stop() == Stop::kDue);
  test = initial;
  e.growth_us = 13000;
  EXPECT_EQ(send(test, 1040, 2), 385);
  EXPECT_TRUE(test.stop() == Stop::kPeak);
  e.growth_us = 12999;
  EXPECT_EQ(send(test, 1041, 0), 385);
  test = initial;
  EXPECT_EQ(send(test, 1040, 3), 385);
  EXPECT_TRUE(test.stop() == Stop::kPeak);
  test = initial;
  ++sample.outstanding;
  EXPECT_EQ(send(test, 1040, 2), 385);
  EXPECT_TRUE(test.stop() == Stop::kOutstanding);
  test = initial;
  sample.outstanding = 3500;
  e.growth_us = 4999;
  EXPECT_EQ(send(test, 1048, 2), 480);
  test = initial;
  EXPECT_EQ(send(test, 1049, 2), 385);
  EXPECT_TRUE(test.stop() == Stop::kReserve);

  // Progress on time permits another decision but cannot rebase the
  // original 1100 bytes to the new outstanding balance of 2100 bytes.
  auto edge = initial;
  EXPECT_EQ(send(edge, 1040, 2), 480);
  sample.outstanding = 2100;
  e.last_sent = 1010;
  EXPECT_EQ(send(edge, 1060, 2, 1054), 480);
  sample.outstanding = 3501;
  EXPECT_EQ(send(edge, 1094, 2, 1054), 385);
  EXPECT_TRUE(edge.stop() == Stop::kOutstanding);
  test = initial;
  EXPECT_EQ(send(test, 1060, 1, 1056), 385);
  EXPECT_TRUE(test.stop() == Stop::kDue);
}

TEST(VideoPacerTest, WaitForFeedback) {
  using Rule = remote_desktop::test::H264BoostAllowance;
  using Stop = Rule::Stop;
  using Policy = Rule::Policy;
  const remote_desktop::test::H264ResumeRetry::Window boost{6726, 98, 97,
                                                            2632, 0,  118};
  remote_desktop::test::H264WindowRetry::Sample sample{
      {13660, 300, 300, 7000, 0, 355}, 1100, 0, false};
  remote_desktop::test::H264ResumeProbe::Evidence e{550, 18000, 960,
                                                    590, 3000,  false};
  auto send = [&](Rule& rule, int now, int batch, int sent) {
    e.last_sent = sent;
    return rule.Ceiling(now, batch, 1200, e, boost, sample, 800, 1);
  };

  Rule wait(Policy::kWaitForFeedback, 60, 120);
  EXPECT_EQ(send(wait, 1000, 995, 960), 385);
  EXPECT_EQ(send(wait, 1025, 995, 960), 385);
  EXPECT_EQ(send(wait, 1050, 995, 960), 385);
  EXPECT_EQ(wait.credits(), 0);
  EXPECT_TRUE(wait.stop() == Stop::kNone);
  // The next dequeue is after the deadline. The batch itself was on time.
  auto allowed = wait;
  EXPECT_EQ(send(allowed, 1075, 1055, 1030), 480);
  EXPECT_EQ(allowed.credits(), 2);
  EXPECT_EQ(send(allowed, 1095, 1055, 1030), 480);
  EXPECT_EQ(send(allowed, 1115, 1055, 1030), 385);
  EXPECT_TRUE(allowed.stop() == Stop::kDue);
  EXPECT_EQ(send(allowed, 1140, 1130, 1110), 385);

  auto test = wait;
  EXPECT_EQ(send(test, 1055, 995, 960), 385);
  EXPECT_TRUE(test.stop() == Stop::kDue);
  test = wait;
  EXPECT_EQ(send(test, 1075, 1056, 1030), 385);
  EXPECT_TRUE(test.stop() == Stop::kDue);
  test = wait;
  EXPECT_EQ(send(test, 1075, 1055, 960), 385);
  EXPECT_TRUE(test.stop() == Stop::kInvalid);
  test = wait;
  EXPECT_EQ(send(test, 1075, 1050, 1030), 385);
  EXPECT_TRUE(test.stop() == Stop::kInvalid);

  // Recheck the original backlog, peak and concurrent traffic on release.
  sample.outstanding = 3501;
  test = wait;
  EXPECT_EQ(send(test, 1085, 1055, 1030), 385);
  EXPECT_TRUE(test.stop() == Stop::kOutstanding);
  sample.outstanding = 1100;
  e.growth_us = 20000;
  test = wait;
  EXPECT_EQ(send(test, 1075, 1055, 1030), 385);
  EXPECT_TRUE(test.stop() == Stop::kRisk);
  e.growth_us = 3000;
  sample.pending_rtx = true;
  test = wait;
  EXPECT_EQ(send(test, 1075, 1055, 1030), 385);
  EXPECT_TRUE(test.stop() == Stop::kRisk);
}

TEST(VideoPacerTest, Feedback) {
  using remote_desktop::test::H264PacingFeedback;
  H264PacingFeedback fast;
  EXPECT_TRUE(!fast.CanTry(400000));
  fast.Received(0, 9000000);
  fast.Received(99000, 9099000);
  EXPECT_TRUE(!fast.CanTry(100000));
  fast.Received(100000, 9100000);
  EXPECT_TRUE(fast.CanTry(250000));
  EXPECT_TRUE(!fast.CanTry(250001));
  EXPECT_TRUE(!fast.CanTry(99999));
  fast.Received(90000, 9600000);  // Reordered report.
  EXPECT_TRUE(fast.CanTry(200000));
  auto missing = fast;
  missing.Lost();
  EXPECT_TRUE(!missing.CanTry(200000));

  // Two 480 kbit/s relay traces. Times are relative to the first packet
  // in each clock. The original pacer fell back at 638 and 590 ms.
  for (bool newer : {false, true}) {
    H264PacingFeedback samples;
    samples.Received(0, 0);
    remote_desktop::test::H264PacingProbe probe(1, 1, 0);
    probe.OnVideo(1, 2, false);
    const int resume_ms = newer ? 408 : 414;
    EXPECT_EQ(*probe.Ceiling(resume_ms, 2000, &samples), 385);
    samples.Received(newer ? 342000 : 344000, 343000);
    EXPECT_EQ(*probe.Ceiling(resume_ms, 2000, &samples), 650);
    if (newer) {
      samples.Received(408000, 428000);
      EXPECT_EQ(*probe.Ceiling(464, 2000, &samples), 385);
    } else {
      samples.Received(422000, 438000);
      EXPECT_EQ(*probe.Ceiling(451, 2000, &samples), 650);
      samples.Received(435000, 464000);
      EXPECT_EQ(*probe.Ceiling(513, 2000, &samples), 385);
    }
    samples.Received(600000, 600000);
    EXPECT_EQ(*probe.Ceiling(610, 2000, &samples), 385);
    EXPECT_EQ(*probe.Ceiling(610, 2000), 650);
    probe.OnMarker(1, 1);
    EXPECT_TRUE(!probe.Ceiling(611, 2000, &samples));
  }
}

TEST(VideoPacerTest, Resume) {
  using remote_desktop::test::H264PacingProbe;
  H264PacingProbe probe(1, 1, 0);
  EXPECT_EQ(*probe.Ceiling(400, 2000), 385);
  probe.OnVideo(1, 2, false);
  EXPECT_EQ(*probe.Ceiling(401, 2000), 650);
  EXPECT_EQ(*probe.Ceiling(402, 320), 385);
  EXPECT_EQ(*probe.Ceiling(403, 2000), 385);
  probe.OnMarker(1, 2);
  EXPECT_TRUE(probe.Ceiling(404, 2000));
  probe.OnMarker(1, 1);
  EXPECT_TRUE(!probe.Ceiling(405, 2000));
  for (int cancel : {0, 1, 2}) {
    H264PacingProbe before(1, 1, 0);
    before.OnVideo(1, 2, false);
    EXPECT_EQ(*before.Ceiling(349, 1300), 385);
    EXPECT_EQ(*before.Ceiling(350, 1300), 650);
    if (cancel == 0) {
      before.OnVideo(1, 3, true);
    }
    if (cancel == 1) {
      before.OnVideo(2, 3, false);
    }
    EXPECT_TRUE(!before.Ceiling(cancel == 2 ? 3000 : 351, 2000));
  }
  Resume(320, true, true);
  Resume(2000, true, true);
  EXPECT_EQ(Resume(320, true), Resume(320, false));
  EXPECT_LT(Resume(2000, true), Resume(2000, false));
}

}  // namespace

TEST(VideoPacerTest, AudioAccounting) {
  for (int kbps : {216, 238}) {
    EXPECT_GT(AudioTrain(kbps, true), AudioTrain(kbps, false));
  }
}

TEST(VideoPacerTest, QueuedKeyReplacement) {
  for (bool enable : {false, true}) {
    if (enable && !HasSwitch<PacingController::Configuration>()) {
      continue;
    }
    for (bool old_key : {false, true}) {
      for (bool replace : {false, true}) {
        CheckReplacement(enable, old_key, replace, 320, 320);
        CheckReplacement(enable, old_key, replace, 280, 560);
        CheckReplacement(enable, old_key, replace, 560, 280);
      }
    }
  }
}
