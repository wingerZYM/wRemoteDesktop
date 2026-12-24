#include <cstdio>

#include "base/functional/bind.h"
#include "remote_desktop/shared/h264_observation.h"
#include "remote_desktop/shared/h264_send_budget.h"
#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/shared/video_sample.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
using namespace remote_desktop;

TEST(VideoRateReplayTest, H264Observation) {
  using Watch = H264Observation;
  Watch::Enable(true);
  Watch watch;
  EncodedTotals encoded{7, 0, 0, 0};
  Watch::Report(43, 1, encoded, 0);
  auto input = [&](int64_t now, bool key = false, bool replacement = false,
                   bool changed = false, int width = 160) {
    watch.Input(now, changed, key, key && !replacement, replacement, width, 64,
                [](int x, int y) -> uint8_t { return (x ^ y) & 1 ? 0 : 255; });
  };
  auto sent = [&](bool key, int qp, uint64_t size, uint32_t timestamp) {
    ++encoded.frames;
    encoded.keys += key;
    encoded.bytes += size;
    watch.Completed(true, key, qp, size, timestamp, encoded);
  };
  // An ordinary key needs no external QP to measure primary progress.
  input(100, true);
  sent(true, 0, 69321, 99);
  Watch::Primary(43, 99, false, 500);
  Watch::Report(43, 1, encoded, 200);
  input(300);
  EXPECT_TRUE(!Watch::Report(43, 1, encoded, 400).progress);
  Watch::Primary(43, 99, true, 60169);
  Watch::Report(43, 1, encoded, 500);
  Watch::Primary(44, 99, true, 8000);
  Watch::Primary(43, 99, false, 4633);
  watch.Input(
      625, false, false, false, false, 160, 64,
      [](int, int) -> uint8_t { return 0; }, true);
  input(680);
  auto p = Watch::Report(43, 1, encoded, 700).progress;
  EXPECT_TRUE(p && p->key_bytes == 69321 && p->reported_queue == 9152 &&
              p->input_queue == 4519 && p->age_ms == 125 && p->candidate);
  Watch::Primary(43, 99, false, 4616);
  input(710);
  p = Watch::Report(43, 1, encoded, 750).progress;
  EXPECT_TRUE(p && !p->input_queue);
  input(749);
  input(2001);
  EXPECT_TRUE(!Watch::Report(43, 1, encoded, 2100).progress);
  Watch::Primary(43, 99, false, 2048);
  input(2200);
  EXPECT_TRUE(!Watch::Report(43, 1, encoded, 2300).progress);
  Watch::Primary(43, 100, true, 42);
  input(2400);
  EXPECT_TRUE(!Watch::Report(43, 1, encoded, 2500).progress);

  int64_t t = 3000;
  auto wave = [&](uint64_t bytes, int width = 160, int qp = 51) {
    input(t++, true);
    sent(true, 51, 68000, 101);
    input(t++, true, true, false, width);
    sent(true, qp, bytes, 102);
    return Watch::Report(43, 1, encoded, t++).estimate;
  };
  auto delta = [&](int qp = 46) {
    input(t++);
    sent(false, qp, 65013, 103);
    return Watch::Report(43, 1, encoded, t++).estimate;
  };
  auto e = wave(69259);
  EXPECT_TRUE(e && !e->history && !e->actual_bytes);
  e = delta();
  EXPECT_TRUE(e && e->actual_bytes == 65013 && e->actual_qp == 46);
  e = wave(69321);
  EXPECT_TRUE(e && e->history && e->qp46_bytes == 67151);
  // No accepted output in this wave. Do not reuse the older delta.
  e = wave(69321);
  EXPECT_TRUE(e && !e->history && e->qp46_bytes == 86652);
  EXPECT_TRUE(delta(47));
  EXPECT_TRUE(!wave(69321)->history);
  EXPECT_TRUE(delta());
  EXPECT_TRUE(!wave(69321, 176)->history);
  EXPECT_TRUE(delta());
  EXPECT_TRUE(!wave(80000, 176)->history);
  input(t++, false, false, true);
  EXPECT_TRUE(!delta());
  EXPECT_TRUE(!wave(80000, 176)->history);
  EXPECT_TRUE(delta());
  EXPECT_TRUE(!wave(80000, 176, 50));
  EXPECT_TRUE(!delta());
  EXPECT_TRUE(!wave(80000, 176)->history);
  EXPECT_TRUE(delta());
  ++encoded.generation;
  EXPECT_TRUE(!Watch::Report(43, 1, encoded, t++).estimate);
  EXPECT_TRUE(!wave(80000, 176)->history);
  EXPECT_TRUE(delta());
  EXPECT_TRUE(!Watch::Report(43, 2, encoded, t++).estimate);
  EXPECT_TRUE(!Watch::Report(std::nullopt, 2, encoded, t++).progress);
  Watch::Report(43, 1, encoded, t++);
  EXPECT_TRUE(!wave(80000, 176)->history);
  input(t++);
  watch.Completed(false, false, 46, 65013, 103, encoded);
  EXPECT_TRUE(!wave(80000, 176)->history);
  Watch::Enable(false);
  EXPECT_TRUE(!Watch::Enabled());
}

TEST(VideoRateReplayTest, H264Retry) {
  using Budget = H264SendBudget;
  EXPECT_EQ(*Budget::PollDelay(419), 500);
  EXPECT_TRUE(!Budget::PollDelay(420));
  EXPECT_TRUE(!Budget::PollDelay(500));
  EXPECT_EQ(*Budget::PollDelay(501), 421);
  EXPECT_EQ(*Budget::PollDelay(550), 470);
  EXPECT_EQ(*Budget::PollDelay(580), 500);

  allow_h264_refinement = true;
  const auto epoch = refinement_epoch.load();
  Budget budget;
  std::shared_ptr<Budget::Retry> retry;
  Budget::Request request;
  int queries = 0;
  auto schedule = base::BindRepeating(
      [](Budget::Request* saved, int* count, Budget::Request weak, int64_t ms) {
        EXPECT_EQ(ms, 6550);
        *saved = weak;
        ++*count;
      },
      &request, &queries);
  VideoReading reading;
  VideoIntervals regular;
  auto periodic = [&] {
    auto interval = regular.Push(reading);
    budget.Observe(reading, interval, reading.time_ms, reading.time_ms * 1000,
                   schedule);
    return interval;
  };
  auto seed = [&](int burst = 120000, bool loss = false,
                  bool mixed_key = false) {
    budget.Reset();
    retry.reset();
    regular.Reset();
    reading = {};
    reading.time_ms = 3550;
    reading.streams["video"] = {};
    EXPECT_TRUE(!periodic());
    for (int sent : {30000, 30000, 35000}) {
      reading.time_ms += 1000;
      if (reading.time_ms == 4550) {
        reading.encoded.bytes += burst;
        ++reading.encoded.frames;
        if (mixed_key) {
          ++reading.encoded.frames;
          ++reading.encoded.keys;
        }
      }
      reading.streams["video"].payload += sent;
      if (loss && sent == 35000) {
        ++reading.streams["video"].nack;
      }
      EXPECT_TRUE(periodic());
    }
  };
  H264RefinementBudget frame{0, epoch, 63700, 51};
  auto choose = [&](int now = 6550, int qp = 41, int kbps = 354, int hrd = 0) {
    return budget.SelectQp(frame, now, kbps, hrd, qp, reading.encoded, retry);
  };
  auto defer = [&] {
    const int before = queries;
    EXPECT_TRUE(!choose());
    EXPECT_EQ(queries, before + 1);
    EXPECT_TRUE(budget.Pending(request, 7050));
    EXPECT_TRUE(!budget.Pending(request, 7100));
  };
  auto update = [&](int sent) {
    reading.time_ms = 7050;
    reading.streams["video"].payload += sent;
    budget.Update(request, reading, 7050, 7050000);
  };

  // With no measurable queue, only a nearly drained, otherwise viable
  // replacement can re-check. Never inherit a raised encoder allocation.
  int early = 0;
  auto inspect = [&](int fullness, int kbps, int now = 6550, int qp = 41) {
    return budget.SelectQp(frame, now, kbps, fullness, qp, reading.encoded,
                           retry, &early);
  };
  for (int hrd : {-1, 1, 10, 11}) {
    EXPECT_TRUE(!inspect(hrd, 354));
    EXPECT_EQ(early, hrd == 1 || hrd == 10 ? 354 : 0);
  }
  EXPECT_TRUE(!inspect(5, 120));
  EXPECT_EQ(early, 0);
  EXPECT_TRUE(!inspect(5, 354, 8001));
  EXPECT_EQ(early, 0);
  frame.early_kbps = 354;
  EXPECT_TRUE(inspect(0, 1000, 6583) == 43);
  EXPECT_TRUE(inspect(0, 240, 6583) == 45);
  EXPECT_TRUE(inspect(0, 200, 6583) == 48);
  EXPECT_TRUE(!inspect(0, 240, 6583, 49));
  EXPECT_TRUE(!inspect(1, 1000, 6583));
  EXPECT_EQ(early, 0);
  seed();
  EXPECT_TRUE(!inspect(0, 354));
  EXPECT_TRUE(!retry);
  frame.early_kbps = 0;
  EXPECT_TRUE(!inspect(7, 354));
  EXPECT_EQ(early, 0);
  seed(98000);
  EXPECT_TRUE(!inspect(7, 354));
  EXPECT_EQ(early, 280);
  EXPECT_EQ(queries, 0);

  // 25 KB queued. At 280 kbit/s the cheapest QP 46 needs 79,625 B,
  // just above the available 78,250 B. Suppress unnecessary polls.
  seed();
  EXPECT_TRUE(!choose(6550, 41, 354, 1));
  EXPECT_TRUE(!choose(6550, 51));
  EXPECT_TRUE(!choose(6550, 41, 200));
  EXPECT_TRUE(!choose(7500, 41, 800));
  EXPECT_TRUE(choose(7801, 41, 800) == frame.SelectQp(7801, 800, 0, 41));
  frame.key_bytes = 30000;
  EXPECT_TRUE(choose() == 41);
  frame.key_bytes = 63700;
  seed(95000);
  EXPECT_TRUE(choose() == 43);
  seed(120000, false, true);  // Possible key flush with unknown ordering.
  EXPECT_TRUE(choose() == 43);
  seed(120000, true);
  EXPECT_TRUE(choose() == 43);
  seed();
  ++reading.encoded.frames;
  EXPECT_TRUE(choose() == 43);
  seed();
  allow_h264_refinement = false;
  EXPECT_TRUE(!choose());
  allow_h264_refinement = true;
  EXPECT_EQ(queries, 0);

  for (bool replacement : {true, false}) {
    frame.replacement = replacement;
    seed();
    defer();
    // Throughput rises to 354. Using it or the new encoder allocation
    // would mistakenly allow QP 45 or better. Keep the original 280.
    update(22125);
    EXPECT_TRUE(choose(7100, 41, 1000) == 46);
    EXPECT_TRUE(!choose(7650, 41, 1000));
    // The side report did not advance the periodic baseline.
    reading.time_ms = 7550;
    reading.streams["video"].payload += 20000;
    const auto next = periodic();
    EXPECT_EQ(next->duration_ms, 1000);
    EXPECT_EQ(next->primary_bytes, 42125u);
  }
  frame.replacement = true;
  seed();
  defer();
  update(15000);  // 240 kbit/s, still backlogged.
  EXPECT_TRUE(choose(7100) == 48);
  seed();
  defer();
  update(22125);
  EXPECT_TRUE(choose(7100, 41, 240) == 48);  // The encoder cap fell instead.
  seed();
  defer();
  update(22125);
  EXPECT_TRUE(!choose(7100, 51));  // No useful improvement at the actual QP.
  seed();
  defer();
  update(22125);
  EXPECT_TRUE(!inspect(1, 354, 7100));
  EXPECT_EQ(early, 0);  // No early check on a supplemental report.

  // An earlier QP 46 would have cost 41,250 B. Price QP 41 anew
  // after the queue drains and the rate controller changes its choice.
  frame.key_bytes = 33000;
  seed(158250);
  EXPECT_TRUE(!choose(6550, 46));
  EXPECT_TRUE(retry);
  update(62500);
  EXPECT_TRUE(choose(7100, 41) == 41);
  frame.key_bytes = 63700;

  // The regular report can also supply the update. Rolling the burst
  // out of the three-sample history is not proof it was all sent.
  for (int sent : {20000, 22125}) {
    seed();
    defer();
    reading.time_ms = 7050;
    reading.streams["video"].payload += sent;
    EXPECT_TRUE(periodic());
    EXPECT_TRUE(choose(7100) == (sent == 22125 ? 46 : 47));
  }
  seed();
  defer();
  update(22125);
  ++frame.key_bytes;
  EXPECT_TRUE(!choose(7100));  // A replacement IDR invalidates the quoted size.
  --frame.key_bytes;
  seed();
  defer();
  reading.time_ms = 6600;
  reading.streams["video"].payload += 22125;
  budget.Update(request, reading, 6600, 6600000);
  EXPECT_TRUE(!choose(7900));  // Delayed input, report is older than 1,250 ms.
  for (int fault = 0; fault < 12; ++fault) {
    seed();
    defer();
    auto extra = reading;
    extra.time_ms = 7050;
    auto& rtp = extra.streams["video"];
    rtp.payload += 22125;
    int64_t stamp = 7050000;
    switch (fault) {
      case 0:
        stamp = 6550000;
        break;  // Cached RTCStatsReport.
      case 1:
        ++rtp.retransmitted;
        break;
      case 2:
        ++rtp.nack;
        break;
      case 3:
        ++rtp.pli;
        break;
      case 4:
        ++extra.route;
        break;
      case 5:
        ++extra.encoded.generation;
        break;
      case 6:
        ++extra.encoded.frames;
        break;
      case 7:
        rtp.payload = 0;
        break;
      case 8:
        rtp.payload -= 22125;
        break;
      case 9:
        extra.streams["other"] = {};
        break;
      case 10:
        budget.Reset();
        break;
      case 11:
        ++reading.encoded.keys;
        break;
    }
    budget.Update(request, extra, 7050, stamp);
    EXPECT_TRUE(!choose(7100));
  }
  seed();
  defer();
  EXPECT_TRUE(!choose(7100));  // No update. A late callback cannot revive it.
  update(22125);
  EXPECT_TRUE(!choose(7650));
  seed();
  defer();
  retry.reset();  // Motion or a new key cancels before the poll.
  EXPECT_TRUE(!budget.Pending(request, 7050));
  seed();
  defer();
  update(22125);
  ++refinement_epoch;
  EXPECT_TRUE(!choose(7100));
  allow_h264_refinement = false;
}

TEST(VideoRateReplayTest, Rates) {
  EncoderRate rate;
  EXPECT_EQ(rate.Update(3000), 3000);
  EXPECT_EQ(rate.Update(5500), 3313);
  for (int i = 0; i < 149; ++i) {
    rate.Update(5500);
  }
  EXPECT_EQ(rate.Update(5500), 5500);
  EXPECT_EQ(rate.Update(4125), 4125);
  EXPECT_EQ(rate.Update(2500), 2500);
  EXPECT_EQ(rate.Update(300), 300);
  EXPECT_EQ(rate.Update(0), 0);
  EXPECT_EQ(rate.Update(-1), 0);
  EXPECT_EQ(rate.Update(301), 301);
  auto regular = rate;
  for (int i = 0; i < 7; ++i) {
    regular.Update(800);
  }
  EXPECT_EQ(rate.Update(800, 30), regular.Update(800));
  EXPECT_EQ(rate.Update(200, 8), 200);
  rate = {};
  EXPECT_EQ(rate.Update(5500), 5500);
  EXPECT_EQ(rate.Update(1000000), 17313);
  const auto limits = VideoSendRates(true, "tls", 300, 0, 5500000);
  host_video_limit_bps.store(limits.maximum);
  EXPECT_EQ(rate.Update(BoundedEncoderKbps(8000)), 300);
  host_video_limit_bps.store(kMaxVideoBps);
  EXPECT_EQ(BoundedEncoderKbps(200), 200);
  host_video_limit_bps.store(1000);
  EXPECT_EQ(BoundedEncoderKbps(3000), 1);
  host_video_limit_bps.store(kMaxVideoBps);
  rate = {};
  EXPECT_EQ(rate.Update(4000), 4000);
  EXPECT_EQ(rate.Update(4600), 4075);  // Even a 15% increase makes progress.
  for (int i = 0; i < 150; ++i) {
    rate.Update(4600);
  }
  EXPECT_EQ(rate.Update(4600), 4600);
}

TEST(VideoRateReplayTest, PacketTiming) {
  VideoIntervals intervals;
  VideoReading sample;
  auto& a = sample.streams["a"];
  auto& b = sample.streams["b"];
  auto push = [&] {
    sample.time_ms += 1000;
    a.payload += 600;
    a.retransmitted += 100;
    return intervals.Push(sample);
  };
  a.timing = PacketSendTiming{100, 1000};
  b.timing = PacketSendTiming{10, 2000};
  EXPECT_TRUE(!push());
  auto delta = push();
  EXPECT_TRUE(delta && delta->timing);
  EXPECT_EQ(delta->timing->packets, 0u);
  EXPECT_EQ(delta->timing->delay_us, 0u);
  a.timing = PacketSendTiming{106, 41000};
  b.timing = PacketSendTiming{12, 102000};
  delta = push();
  EXPECT_TRUE(delta && delta->timing);
  EXPECT_EQ(delta->timing->packets, 8u);
  EXPECT_EQ(delta->timing->delay_us, 140000u);
  EXPECT_EQ(delta->primary_bytes, 500u);
  auto no_timing = [&] {
    auto bytes = push();
    EXPECT_TRUE(bytes && !bytes->timing);
    EXPECT_EQ(bytes->retry_bytes, 100u);
  };
  b.timing.reset();
  no_timing();
  b.timing = PacketSendTiming{50, 1000};
  no_timing();  // Both ends of the interval must have the counter.
  b.timing->packets--;
  a.timing->packets += 10;
  no_timing();  // One stream can mask a reset on another.
  b.timing->delay_us--;
  no_timing();
  b.timing->delay_us++;
  no_timing();  // No new packets but a growing delay sum.
  b.timing->packets++;
  b.timing->delay_us += 200;
  delta = push();
  EXPECT_TRUE(delta && delta->timing);
  a.timing->packets += 1'000'000'000'000;
  b.timing->packets++;
  no_timing();
  ++sample.route;
  EXPECT_TRUE(!push());
}

TEST(VideoRateReplayTest, Intervals) {
  VideoIntervals intervals;
  VideoReading sample;
  sample.route = 1;
  sample.streams["first"] = {100, 40, 3, 2};
  sample.streams["second"] = {200, 10, 1, 0};
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms = 1000;
  sample.encoded = {0, 900, 30, 1};
  sample.streams["first"] = {600, 140, 6, 2};
  sample.streams["second"] = {700, 10, 2, 1};
  auto delta = intervals.Push(sample);
  ASSERT_TRUE(delta);
  EXPECT_EQ(delta->duration_ms, 1000);
  EXPECT_EQ(delta->primary_bytes, 900u);
  EXPECT_EQ(delta->retry_bytes, 100u);
  EXPECT_EQ(delta->nack, 4u);
  EXPECT_EQ(delta->pli, 1u);
  EXPECT_EQ(delta->keys, 1u);
  EXPECT_EQ(delta->encoded_bytes, 900u);
  // Out-of-order data must not overwrite the last good reading.
  sample.time_ms = 900;
  sample.streams["first"].payload = 800;
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms = 2000;
  delta = intervals.Push(sample);
  EXPECT_TRUE(delta && delta->primary_bytes == 200u);
  sample.time_ms += 1000;
  delta = intervals.Push(sample);
  EXPECT_TRUE(delta && delta->primary_bytes == 0u);  // Idle.
  sample.time_ms += 1000;
  ++sample.route;
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms += 1000;
  ++sample.encoded.generation;
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms += 1000;
  sample.streams["first"].payload = 450;
  sample.streams["second"].payload += 1000;
  EXPECT_TRUE(!intervals.Push(sample));  // A reset hidden by another stream.
  sample.time_ms += 1000;
  sample.streams["first"].retransmitted += 1;
  EXPECT_TRUE(!intervals.Push(sample));  // RTX exceeds total bytes.
  sample.time_ms += 1000;
  sample.streams.erase("second");
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms += 4000;
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms += 1000;
  EXPECT_TRUE(intervals.Push(sample));
  sample.streams.clear();
  EXPECT_TRUE(!intervals.Push(sample));
  sample.time_ms += 1000;
  sample.streams["first"] = {};
  EXPECT_TRUE(!intervals.Push(sample));
}
}  // namespace
