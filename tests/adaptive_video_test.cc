#include "remote_desktop/shared/adaptive_video.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>

#include "remote_desktop/shared/video_rate.h"
#include "testing/gtest/include/gtest/gtest.h"

using namespace remote_desktop;

namespace {
TEST(AdaptiveVideoTest, EarlyRefresh) {
  H264Refresh stream;
  auto input = [&](int ms) {
    return stream.Capture(ms, false, false, true, true, 1);
  };
  auto arm = [&](int ms = 6461) {
    EXPECT_TRUE(stream.Capture(0, false, true, true, true, 1, true));
    stream.Completed(true, 152758, 51, true);
    EXPECT_TRUE(stream.Capture(5000, false, true, true, true, 1));
    stream.Completed(true, 81439, 51, true);
    EXPECT_TRUE(input(ms) && stream.candidate());
    stream.RequestEarlyCheck(354);
  };
  arm();
  stream.Completed(false);
  EXPECT_TRUE(input(6494) && stream.candidate()->early_kbps == 354);
  stream.RequestEarlyCheck(900);
  stream.Completed(false);
  EXPECT_TRUE(!input(6527));
  EXPECT_TRUE(input(7011) && !stream.candidate()->early_kbps);
  stream.RequestEarlyCheck(900);
  stream.Completed(false);
  EXPECT_TRUE(!input(7044));
  arm();
  stream.Completed(false);
  EXPECT_TRUE(input(6494));
  stream.Completed(true, 97860, 46);
  EXPECT_TRUE(!input(7011));
  EXPECT_TRUE(input(7044) && stream.candidate()->best_qp == 46);
  stream.Completed(false);
  arm();
  stream.Completed(false, 500);
  EXPECT_TRUE(!input(6494));  // Already encoded, rejected by WebRTC.
  arm();
  stream.Completed(false);
  EXPECT_TRUE(input(7100) && !stream.candidate()->early_kbps);
  stream.Completed(false);
  for (int qp : {47, 48}) {
    arm();
    stream.Completed(true, 37585, qp);
    EXPECT_TRUE(!input(6494) && !input(7100));
    EXPECT_TRUE(stream.Capture(7200, false, true, true, true, 1));
    stream.Completed(true, 81439, 51, true);
    EXPECT_TRUE(input(7650) && stream.budget()->best_qp == 51);
    stream.Completed(false);
  }
  arm(7980);
  stream.Completed(false);
  EXPECT_TRUE(!input(8013));
  for (int cancel : {0, 1, 2, 3, 4}) {
    arm();
    stream.Completed(false);
    const bool scheduled =
        stream.Capture(6494, cancel == 0, cancel == 1, cancel != 2, cancel != 3,
                       cancel == 4 ? 2 : 1);
    EXPECT_TRUE(scheduled == (cancel < 2));
    EXPECT_TRUE(!stream.candidate());
    if (scheduled) {
      stream.Completed(true);
    }
    EXPECT_TRUE(!input(6527));
  }
}

TEST(AdaptiveVideoTest, StopCadence) {
  H264Refresh stream;
  auto input = [&](int ms, bool stop = false) {
    return stream.Capture(12000 + ms, false, stop, true, true, 1, stop);
  };
  EXPECT_TRUE(input(0, true));
  stream.Completed(true, 78000, 51, true);
  EXPECT_TRUE(!input(499));
  EXPECT_TRUE(input(500) && stream.refining());
  stream.Completed(false);
  EXPECT_TRUE(input(6018) && !stream.candidate());
  stream.Completed(true, 350, 51);
  EXPECT_TRUE(!input(6550));
  EXPECT_TRUE(!input(6567));
  // Early inputs do not push the deadline forward. An encoder skip on an
  // accepted attempt consumes the slot, just like an encoded frame.
  EXPECT_TRUE(input(6568) && stream.refining());
  EXPECT_TRUE(stream.candidate() && !stream.candidate()->replacement);
  EXPECT_TRUE(stream.candidate()->key_bytes == 78000);
  stream.Completed(false);
  EXPECT_TRUE(!input(7100));
  EXPECT_TRUE(input(7133) && stream.candidate());
  stream.Completed(true, 92000, 45);
  EXPECT_TRUE(!input(7650));
  EXPECT_TRUE(input(7683) && !stream.candidate());
  stream.Completed(false);
  EXPECT_TRUE(!input(8233));
  constexpr int second_stop = 10000;
  EXPECT_TRUE(input(second_stop, true));
  stream.Completed(true, 78000, 51, true);
  int count = 0;
  for (int ms = 0; ms <= 8500; ++ms) {
    if (input(second_stop + ms)) {
      EXPECT_TRUE(ms == 500 + 550 * count && ms <= kH264RefineWindowMs);
      ++count;
      stream.Completed(false);
    }
  }
  EXPECT_TRUE(count == 14);
}

TEST(AdaptiveVideoTest, RefinementRetry) {
  // At 30 fps both 550 ms and 1,100 ms reach the smoothing step cap.
  // A rejected input has already advanced the rate. A missing one has not.
  EncoderRate rate;
  EXPECT_TRUE(rate.Update(155) == 155);
  auto repeated = rate;
  EXPECT_TRUE(rate.Update(354, 30) == 287);
  auto absent = rate;
  const int early = rate.Update(354, 16);
  const int retry = rate.Update(354, 16);
  EXPECT_TRUE(early == 333 && retry == 349);
  EXPECT_TRUE(absent.Update(354, 30) == early);

  // Replay the same raw controller QP with a busy and a drained buffer.
  // The second attempt must price a different delta if refinement changes.
  constexpr int64_t pixels = 2048 * 1080;
  EXPECT_TRUE(StillDeltaQp(51, 9, early, pixels) == 51);
  EXPECT_TRUE(StillDeltaQp(51, 0, retry, pixels) == 41);

  // An IDR at 5 s changes the reference, but leaves the stop clock intact.
  EXPECT_TRUE(repeated.Update(185) == 159);
  EXPECT_TRUE(repeated.Update(354, 30) == 290);
  auto missed = repeated;
  const H264RefinementBudget budget{0, 1, 46384, 51};
  EXPECT_TRUE(budget.SelectQp(6550, repeated.Update(354, 16), 0, 41) == 41);
  EXPECT_TRUE(budget.SelectQp(7100, repeated.Update(354, 16), 0, 41) == 42);
  EXPECT_TRUE(budget.SelectQp(7100, missed.Update(354, 30), 0, 41) == 43);
}

TEST(AdaptiveVideoTest, LateKeyBudget) {
  H264Refresh stream;
  constexpr int start = 12000;
  auto capture = [&](int offset, bool key = false, bool changed = false,
                     bool adaptive = true, uint64_t epoch = 2) {
    return stream.Capture(start + offset, changed, key, adaptive, true, epoch,
                          offset == 0);
  };
  auto arm = [&] {
    EXPECT_TRUE(capture(0, true));
    stream.Completed(true, 152758, 51, true);
    EXPECT_TRUE(capture(3200) && stream.refining() && !stream.budget());
    stream.Completed(false);
    EXPECT_TRUE(capture(5000, true) && !stream.budget());
    stream.Completed(true, 81439, 51, true);
    EXPECT_TRUE(!stream.budget());
    EXPECT_TRUE(capture(6000) && stream.budget());
  };
  arm();
  const auto budget = *stream.budget();
  EXPECT_TRUE(budget.epoch == 2 && budget.key_bytes == 81439);
  EXPECT_TRUE(budget.stop_ms == start && budget.best_qp == 51);
  auto choose = [&](int ms, int kbps, int fullness = 0, int qp = 41) {
    return budget.SelectQp(start + ms, kbps, fullness, qp);
  };
  EXPECT_TRUE(!choose(7650, 354));
  EXPECT_TRUE(choose(7650, 450) == 46);
  EXPECT_TRUE(choose(7650, 486) == 45);
  EXPECT_TRUE(choose(7650, 600) == 44);
  EXPECT_TRUE(choose(7650, 750) == 43);
  EXPECT_TRUE(choose(7650, 800) == 42);
  EXPECT_TRUE(choose(7650, 1000) == 41);
  EXPECT_TRUE(choose(6000, 486) == 43);  // Three seconds, not the full 3.5 s.
  EXPECT_TRUE(choose(6000, 1000, 0, 39) == 39);
  EXPECT_TRUE(choose(7650, 1000, 0, 45) == 45);
  EXPECT_TRUE(!choose(6000, 1000, 0, 47));
  EXPECT_TRUE(!choose(6000, 1000, 1));
  EXPECT_TRUE(!choose(6000, 0));
  EXPECT_TRUE(!choose(-1, 1000));
  EXPECT_TRUE(choose(8000, 1000) == 42);
  EXPECT_TRUE(!choose(8001, 1000));
  auto partial = [&](int rate, uint64_t queued, int qp = 41) {
    return budget.SelectQp(start + 7100, rate, 0, qp, queued, true);
  };
  EXPECT_TRUE(partial(354, 0) == 46);
  EXPECT_TRUE(partial(320, 3208) == 47);
  EXPECT_TRUE(partial(320, 3209) == 48);
  EXPECT_TRUE(partial(240, 7496) == 48);
  EXPECT_TRUE(!partial(240, 7497));
  EXPECT_TRUE(!partial(240, UINT64_MAX));
  EXPECT_TRUE(partial(320, 0, 48) == 48);
  EXPECT_TRUE(!partial(320, 0, 49));
  EXPECT_TRUE(!budget.SelectQp(start + 8001, 320, 0, 41, 0, true));
  auto other = budget;
  other.replacement = false;
  EXPECT_TRUE(!other.SelectQp(start + 7100, 320, 0, 41, 0, true));
  other.replacement = true;
  other.best_qp = 48;
  EXPECT_TRUE(!other.SelectQp(start + 7100, 320, 0, 41, 0, true));
  stream.Completed(false);
  EXPECT_TRUE(capture(6550) && stream.budget()->best_qp == 51);
  stream.Completed(true, 116912, 44);
  EXPECT_TRUE(capture(7100));
  EXPECT_TRUE(!stream.budget()->SelectQp(start + 7100, 450, 0, 41));
  EXPECT_TRUE(stream.budget()->SelectQp(start + 7100, 1000, 0, 41) == 41);
  stream.Completed(false);
  EXPECT_TRUE(capture(7300, true) && !stream.budget());
  stream.Completed(true, 40000, 51, true);
  EXPECT_TRUE(capture(7650) && stream.budget()->key_bytes == 40000);
  EXPECT_TRUE(stream.budget()->stop_ms == start);
  stream.Completed(false);
  EXPECT_TRUE(!capture(8200) && !stream.budget());
  // New pixels, disabled adaptation and new generations invalidate the
  // old reference. Neither a rejected IDR nor a software key arms it.
  arm();
  EXPECT_TRUE(capture(6100, false, true) && !stream.budget());
  stream.Completed(true);
  EXPECT_TRUE(capture(6300) && !stream.budget());
  stream.Completed(true);
  EXPECT_TRUE(capture(6700) && !stream.budget());
  arm();
  EXPECT_TRUE(!capture(6600, false, false, false) && !stream.budget());
  arm();
  EXPECT_TRUE(!capture(6600, false, false, true, 3) && !stream.budget());
  EXPECT_TRUE(capture(0, true));
  stream.Completed(true, 10000, 51, true);
  EXPECT_TRUE(capture(5000, true));
  stream.Completed(true, 8000, 51, false);
  EXPECT_TRUE(capture(6000) && !stream.budget());
  stream.Completed(true);
  for (bool accepted : {true, false}) {
    EXPECT_TRUE(capture(0, true));
    stream.Completed(true, 10000, 51, true);
    EXPECT_TRUE(capture(5000, true));
    stream.Completed(accepted, 8000, accepted ? 0 : 51, true);
    EXPECT_TRUE(capture(6000) && !stream.budget());
    stream.Completed(true);
  }
}
}  // namespace

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  NetworkPolicy policy;
  if (argc > 1) {
    int rtt, hard, moving;
    int64_t now;
    uint64_t path, previous = 0;
    VideoInterval s;
    while (std::cin >> now >> path >> hard >> rtt >> moving >> s.duration_ms >>
           s.primary_bytes >> s.retry_bytes >> s.pli >> s.frames >> s.keys) {
      int available = -1;
      if (argc > 2 && !(std::cin >> s.encoded_bytes >> available)) {
        return 1;
      }
      int capture = 0;
      if (argc > 3 && !(std::cin >> capture)) {
        return 1;
      }
      if (previous != path) {
        policy.Reset(hard);
      }
      previous = path;
      int temporary_scale = 0;
      if (argc > 4 && !(std::cin >> temporary_scale)) {
        return 1;
      }
      policy.Bound(hard, temporary_scale);
      auto d = policy.Tick(
          now, rtt < 0 ? std::nullopt : std::optional(rtt), s, moving,
          available < 0 ? std::nullopt : std::optional(available), capture);
      std::cout << now << " " << NetworkReason(d.state) << " " << d.cap << "\n";
    }
    return std::cin.eof() ? 0 : 1;
  }
  return RUN_ALL_TESTS();
}

TEST(AdaptiveVideoTest, DownlinkAndPixelBudget) {
  for (auto bad : {"", "1,3", "0,1,0", "1,7,0", "1,3,1", "2,-1,0",
                   "1,3,100000001", "1,3,0,", "1,3,0,0", "4294967296,3,0"}) {
    EXPECT_TRUE(!Downlink::Parse(bad));
  }
  for (auto proto : {"tcp", "tls", "ssltcp"}) {
    Downlink link{3, PathOf(true, proto), 5500000};
    auto p = Downlink::Parse(link.Serialize());
    EXPECT_TRUE(p && p->limit == 5500000 && StreamRelay(p->path));
    EXPECT_TRUE(!StreamRelay(PathOf(false, proto)));
  }
  EXPECT_TRUE(PixelBudget(1280, 720, 30) == 4000000);
  EXPECT_TRUE(PixelBudget(1920, 1080, 30) == 8000000);
  EXPECT_TRUE(PixelBudget(2560, 1440, 15) == 6000000);
  EXPECT_TRUE(PixelBudget(4096, 2160, 30) == 20000000);
  EXPECT_TRUE(PixelBudget(1600, 900, 30) > 4000000 &&
              PixelBudget(1600, 900, 30) < 8000000);
}

TEST(AdaptiveVideoTest, NetworkPolicyAndMotion) {
  NetworkPolicy policy;
  policy.Reset(8000000);
  int64_t now = 0;
  VideoInterval s{1000, 0, 30, 0, 1000000, 0, 0, 0};
  auto tick = [&](int rtt = 10, bool motion = true) {
    return policy.Tick(now += 1000, rtt, s, motion);
  };
  for (int i = 0; i < 10; ++i) {
    EXPECT_TRUE(tick(10, false).cap == 5500000);
  }
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(tick(80).cap == 5500000);
  }
  s.keys = 1;
  EXPECT_TRUE(tick().cap == 5500000);
  s.keys = 0;
  for (int expected : {6325000, 7273750, 8000000}) {
    for (int i = 0; i < 4; i++) {
      EXPECT_TRUE(tick().cap < expected);
    }
    EXPECT_TRUE(tick().cap == expected);
  }
  s.retry_bytes = 120000;
  EXPECT_TRUE(tick(110).cap == 4800000);
  EXPECT_TRUE(tick(110).cap == 4800000);
  s.retry_bytes = 40000;
  EXPECT_TRUE(tick(61).cap == 3600000);
  s.retry_bytes = 0;
  for (int i = 0; i < 14; ++i) {
    EXPECT_TRUE(tick().cap == 3600000);
  }
  EXPECT_TRUE(tick().cap == 4140000);
  EXPECT_TRUE(policy.Bound(2764800) == 2764800);
  EXPECT_TRUE(policy.Bound(6220800) == 2764800);
  for (int i = 0; i < 35; i++) {
    tick();
  }
  EXPECT_TRUE(policy.cap() == 6220800);
  for (int i = 0; i < 3; ++i) {
    policy.Tick(now += 1000, std::nullopt, std::nullopt, false);
  }
  EXPECT_TRUE(policy.cap() == 5500000);
  // A single stream produces and delivers 78% of its cap. Before the cut,
  // this must not relax the ordinary 85% demand requirement.
  policy.Reset(8000000);
  auto limited = [&](std::optional<int> available, bool produce = true,
                     bool deliver = true) {
    VideoInterval v;
    v.duration_ms = 1000;
    v.frames = 24;
    const uint64_t bytes = int64_t{policy.cap()} * 78 / 800;
    v.encoded_bytes = produce ? bytes : 1000;
    v.primary_bytes = deliver ? bytes : 1000;
    return policy.Tick(now += 1000, 10, v, true, available).cap;
  };
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(limited(5500000) == 5500000);
  }
  s.retry_bytes = 200000;
  EXPECT_TRUE(tick(120).cap == 3300000);
  s.retry_bytes = 0;
  for (int i = 0; i < 14; ++i) {
    EXPECT_TRUE(limited(3300000) == 3300000);
  }
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(limited(std::nullopt) == 3300000);
  }
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(limited(3000000) == 3300000);
    EXPECT_TRUE(limited(3300000, false) == 3300000);
    EXPECT_TRUE(limited(3300000, true, false) == 3300000);
    EXPECT_TRUE(tick(10, false).cap == 3300000);
  }
  for (int expected : {3795000, 4364250, 5018887, 5500000}) {
    const int before = policy.cap();
    for (int i = 0; i < 4; ++i) {
      EXPECT_TRUE(limited(before) == before);
    }
    EXPECT_TRUE(limited(before) == expected);
  }
  for (int i = 0; i < 8; ++i) {
    EXPECT_TRUE(limited(5500000) == 5500000);
  }
  // A rising estimate can unlock only the first step after a real cut.
  // Neither a flat estimate nor the pacer alone counts as recovery.
  NetworkPolicy ramp;
  ramp.Reset(8000000);
  ramp.Tick(0, 10, s, true);
  s.retry_bytes = 200000;
  EXPECT_TRUE(ramp.Tick(1000, 120, s, true).cap == 3300000);
  s.retry_bytes = 0;
  auto rising = [&](int available, bool moving = true, int retry = 0,
                    int percent = 80) {
    VideoInterval v{1000};
    v.frames = 20;
    v.primary_bytes = v.encoded_bytes = int64_t{available} * percent / 800;
    v.retry_bytes = retry;
    return ramp.Tick(now += 1000, 10, v, true, available, moving).cap;
  };
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(rising(2400000) == 3300000);
  }
  EXPECT_TRUE(rising(2450000) == 3300000);
  EXPECT_TRUE(rising(2500000) == 3300000);
  EXPECT_TRUE(rising(2650000, false) == 3300000);
  EXPECT_TRUE(rising(2700000) == 3300000);
  EXPECT_TRUE(rising(2750000) == 3300000);
  EXPECT_TRUE(rising(2800000, true, 1) == 3300000);
  EXPECT_TRUE(rising(2650000) == 3300000);
  EXPECT_TRUE(rising(2700000) == 3300000);
  EXPECT_TRUE(rising(2750000) == 3300000);
  EXPECT_TRUE(rising(2800000) == 3300000);
  EXPECT_TRUE(rising(2850000) == 3795000);
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(rising(3050000 + i * 50000) == 3795000);
  }
  // A three-second shallow ramp can still be a constrained link. Two
  // sustained large gains across the 95% boundary are different evidence.
  ramp.Reset(8000000);
  ramp.Tick(now += 1000, 10, s, true);
  s.retry_bytes = 200000;
  EXPECT_TRUE(ramp.Tick(now += 1000, 120, s, true).cap == 3300000);
  s.retry_bytes = 0;
  for (int i = 0; i < 10; ++i) {
    EXPECT_TRUE(rising(2500000) == 3300000);
  }
  // A whole ramp delivering only 68% cannot trigger the early step.
  for (int rate : {2200000, 2400000, 2700000, 2900000, 3100000}) {
    EXPECT_TRUE(rising(rate, true, 0, 68) == 3300000);
  }
  EXPECT_TRUE(rising(2681000) == 3300000);
  EXPECT_TRUE(rising(2727000) == 3300000);
  EXPECT_TRUE(rising(2760000) == 3300000);
  EXPECT_TRUE(rising(2450000) == 3300000);
  EXPECT_TRUE(rising(2800000, true, 0, 68) == 3300000);
  EXPECT_TRUE(rising(3150000) == 3795000);
  // Tightening a hard limit cancels any recovery above it, even when
  // the original viewport returns. A new path also forgets the old cut.
  s.retry_bytes = 200000;
  EXPECT_TRUE(tick(120).cap == 3300000);
  s.retry_bytes = 0;
  EXPECT_TRUE(policy.Bound(3500000) == 3300000);
  for (int i = 0; i < 15; ++i) {
    limited(3300000);
  }
  EXPECT_TRUE(policy.cap() == 3500000);
  policy.Bound(8000000);
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(limited(3500000) == 3500000);
  }
  s.retry_bytes = 200000;
  EXPECT_TRUE(tick(120).cap == 2100000);
  s.retry_bytes = 0;
  policy.Reset(8000000);
  policy.Bound(3300000);
  policy.Bound(8000000);
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(limited(3300000) == 3300000);
  }
  policy.Reset(300000);
  for (int i = 0; i < 10; i++) {
    EXPECT_TRUE(tick().cap == 300000);
  }
  s.retry_bytes = 250000;
  EXPECT_TRUE(tick(130).cap == 300000);
  // Removing a low ceiling must not make a congestion response raise it.
  EXPECT_TRUE(policy.Bound(8000000) == 300000);
  tick(130);
  EXPECT_TRUE(tick(130).cap == 300000);
  policy.Reset(12000000);
  s.retry_bytes = 0;
  for (int i = 0; i < 4; ++i) {
    tick();
  }
  now += 4000;
  EXPECT_TRUE(tick().cap == 5500000);
  policy.Reset(12000000);
  s.retry_bytes = 0;
  s.pli = 1;
  tick();
  s.retry_bytes = 30000;
  EXPECT_TRUE(tick().state == NetworkState::kSevere);
  policy.Reset(12000000);
  EXPECT_TRUE(policy.cap() == 5500000);
  // The desktop is scrolling but the encoder is starved. A keyframe,
  // idle source, isolated PLI or a few retry packets cannot force a cut.
  VideoInterval blocked{1000, 0, 0, 0, 75384, 189806, 0, 0};
  auto stall = [&](int rtt, bool capture = true) {
    return policy.Tick(now += 1000, rtt, blocked, false, 5500000, capture);
  };
  EXPECT_TRUE(stall(10).state == NetworkState::kHold);
  EXPECT_TRUE(stall(208, false).state == NetworkState::kIdle);
  blocked.frames = blocked.keys = 1;
  EXPECT_TRUE(stall(208).state == NetworkState::kHold);
  blocked.frames = blocked.keys = 0;
  blocked.pli = 2;
  EXPECT_TRUE(stall(10).state == NetworkState::kHold);
  blocked.primary_bytes = 1000;
  blocked.retry_bytes = 2000;
  EXPECT_TRUE(stall(208).state == NetworkState::kHold);
  blocked = {1000, 0, 0, 0, 75384, 189806, 0, 0};
  EXPECT_TRUE(stall(208).state == NetworkState::kSevere);
  EXPECT_TRUE(policy.cap() == 3300000);
  // A real 4K Host trace: two deltas during RTX-only delivery, then one
  // small delta and a stale RTT. This is still the same stalled queue.
  VideoInterval trickle{1000, 25851, 2, 0, 0, 80368, 0, 0};
  EXPECT_TRUE(policy.Tick(now += 1000, 356, trickle, true, {}, true).cap ==
              3300000);
  trickle = {1000, 21163, 1, 0, 22890, 46458, 0, 0};
  EXPECT_TRUE(policy.Tick(now += 1000, 356, trickle, true, {}, true).cap ==
              3300000);
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(stall(208).cap == 3300000);
  }
  blocked = {1000, 0, 0, 0, 1000000, 0, 0, 0};
  for (int i = 0; i < 20; ++i) {
    auto d = stall(10);
    EXPECT_TRUE(!d.healthy && d.cap == 3300000);
  }
  // New delta output re-arms the cut. Moderate pressure takes two samples.
  s.pli = s.retry_bytes = 0;
  EXPECT_TRUE(tick().cap == 3300000);
  blocked.retry_bytes = 40000;
  EXPECT_TRUE(stall(70).cap == 3300000);
  EXPECT_TRUE(stall(70).state == NetworkState::kCongested);
  EXPECT_TRUE(policy.cap() == 2475000);
  // Sustained delivery under fresh pressure can still trigger another cut.
  VideoInterval loaded{1000, 300000, 20, 0, 300000, 100000, 0, 0};
  EXPECT_TRUE(policy.Tick(now += 1000, 130, loaded, true, {}, true).cap ==
              2475000);
  EXPECT_TRUE(policy.Tick(now += 1000, 130, loaded, true, {}, true).cap ==
              1485000);
  policy.Reset(12000000);
  EXPECT_TRUE(stall(10).cap == 5500000);
  blocked.primary_bytes = blocked.retry_bytes = 0;
  EXPECT_TRUE(stall(208).state == NetworkState::kMissing);
  // A congested stream producing just two frames per second. The frame
  // and its packets need not land in the same network sample.
  auto begin_sparse = [&]() {
    policy.Reset(8000000);
    VideoInterval baseline{1000, 600000, 27, 0, 600000, 0, 0, 0};
    policy.Tick(now += 1000, 10, baseline, true);
    baseline.retry_bytes = 200000;
    EXPECT_TRUE(policy.Tick(now += 1000, 130, baseline, true).cap == 3300000);
    baseline.retry_bytes = 0;
    for (int i = 0; i < 10; ++i) {
      EXPECT_TRUE(policy.Tick(now += 1000, 10, baseline, true).cap == 3300000);
    }
  };
  VideoInterval slow{1000, 240000, 2, 0, 160000, 0, 0, 0};
  auto sparse = [&](int available = 3300000, bool capture = true) {
    std::swap(slow.encoded_bytes, slow.primary_bytes);
    return policy.Tick(now += 1000, 10, slow, true, available, capture).cap;
  };
  begin_sparse();
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(sparse(3000000) == 3300000);
  }
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(sparse(3300000, false) == 3300000);
  }
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(sparse() == 3300000);
  }
  slow.keys = 1;
  EXPECT_TRUE(sparse() == 3300000);
  slow.keys = 0;
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(sparse() == 3300000);
  }
  EXPECT_TRUE(sparse() == 3795000);
  // Without capture feedback, require a clean five-second window below
  // 2 Mbit/s. Neither a stale estimate nor a draining queue suffices.
  {
    NetworkPolicy low;
    low.Reset(1600000);
    VideoInterval v{1000, 96000, 2, 0, 96000, 0, 0, 0};
    auto send = [&](int estimate, int rtt = 10, bool moving = true) {
      return low.Tick(now += 1000, rtt, v, moving, estimate).cap;
    };
    EXPECT_TRUE(send(1600000) == 1600000);
    v.retry_bytes = 30000;
    EXPECT_TRUE(send(1600000, 130) == 960000);
    v.retry_bytes = 0;
    for (int i = 0; i < 10; ++i) {
      EXPECT_TRUE(send(960000) == 960000);
    }
    auto split_frame = [&](int i) {
      v.encoded_bytes = i % 2 ? 74000 : 98000;
      v.primary_bytes = i % 2 ? 98000 : 80000;
    };
    for (int i = 0; i < 6; ++i) {
      split_frame(i);
      EXPECT_TRUE(send(920000) == 960000);
    }
    v.encoded_bytes = 72000;
    for (int i = 0; i < 5; ++i) {
      EXPECT_TRUE(send(960000) == 960000);
    }
    for (int i = 0; i < 4; ++i) {
      split_frame(i);
      EXPECT_TRUE(send(960000) == 960000);
    }
    EXPECT_TRUE(send(960000, 10, false) == 960000);
    for (int i = 0; i < 4; ++i) {
      split_frame(i);
      EXPECT_TRUE(send(960000) == 960000);
    }
    v.retry_bytes = 1;
    EXPECT_TRUE(send(960000) == 960000);
    v.retry_bytes = 0;
    for (int i = 0; i < 5; ++i) {
      split_frame(i);
      EXPECT_TRUE(send(960000) == (i == 4 ? 1104000 : 960000));
    }
    // Scale both counters with each new budget. A single good interval
    // must not shorten the next window or overshoot the pre-cut limit.
    for (int target : {1269600, 1460040, 1600000}) {
      const int cap = low.cap();
      for (int i = 0; i < 5; ++i) {
        v.encoded_bytes = cap * (i % 2 ? 62 : 82) / 800;
        v.primary_bytes = cap * (i % 2 ? 82 : 67) / 800;
        EXPECT_TRUE(send(cap) == (i == 4 ? target : cap));
      }
    }
    EXPECT_TRUE(low.Bound(800000) == 800000);
    EXPECT_TRUE(low.Bound(1600000) == 800000);
    v.encoded_bytes = v.primary_bytes = 80000;
    for (int i = 0; i < 6; ++i) {
      EXPECT_TRUE(send(800000) == 800000);  // Hard ceiling cancelled recovery.
    }
  }
  begin_sparse();
  slow.encoded_bytes = slow.primary_bytes = 170000;
  for (int i = 0; i < 10; ++i) {
    EXPECT_TRUE(sparse() == 3300000);  // Less than 45% over the window.
  }
  slow.encoded_bytes = 0;
  slow.primary_bytes = 250000;
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(sparse() == 3300000);  // Never count a queue draining alone.
  }
  begin_sparse();
  EXPECT_TRUE(policy.Bound(2000000, true) == 2000000);
  for (int i = 0; i < 6; ++i) {
    EXPECT_TRUE(limited(2000000) == 2000000);
  }
  EXPECT_TRUE(policy.Bound(8000000) == 2000000);
  for (int i = 0; i < 5; ++i) {
    limited(2000000);
  }
  EXPECT_TRUE(policy.cap() == 2300000);
  policy.Reset(8000000);
  EXPECT_TRUE(policy.Bound(2100000, true) == 2100000);
  EXPECT_TRUE(policy.Bound(8000000) == 2100000);
  for (int i = 0; i < 5; ++i) {
    limited(2100000);
  }
  EXPECT_TRUE(policy.cap() == 2415000);
  // At normal fps, a low interval between large frames must not reset
  // five seconds of sustained 70% production and delivery.
  begin_sparse();
  slow.frames = 25;
  slow.encoded_bytes = slow.primary_bytes = 230000;
  for (int i = 0; i < 5; ++i) {
    EXPECT_TRUE(sparse() == 3300000);  // 56% is insufficient at normal fps.
  }
  for (int i = 0; i < 5; ++i) {
    slow.encoded_bytes = slow.primary_bytes = i % 2 ? 270000 : 320000;
    EXPECT_TRUE(sparse() == (i == 4 ? 3795000 : 3300000));
  }
  // A busy visible stream returning to a known cap can take the short
  // window. Retries, a low frame rate, weak delivery or a key interrupt it.
  begin_sparse();
  slow.encoded_bytes = slow.primary_bytes = 310000;
  EXPECT_TRUE(sparse() == 3300000);
  slow.retry_bytes = 100;
  EXPECT_TRUE(sparse() == 3300000);
  slow.retry_bytes = 0;
  slow.frames = 14;
  EXPECT_TRUE(sparse() == 3300000);
  slow.keys = 1;
  EXPECT_TRUE(sparse() == 3300000);
  slow.keys = 0;
  slow.frames = 15;
  EXPECT_TRUE(sparse() == 3300000);
  slow.encoded_bytes = 10000;
  EXPECT_TRUE(sparse() == 3300000);
  slow.encoded_bytes = slow.primary_bytes = 310000;
  EXPECT_TRUE(sparse() == 3300000);
  EXPECT_TRUE(sparse() == 3795000);
  begin_sparse();
  // The last two samples may also straddle a five-second boundary.
  slow.encoded_bytes = slow.primary_bytes = 100000;
  for (int i = 0; i < 3; ++i) {
    EXPECT_TRUE(sparse() == 3300000);
  }
  slow.encoded_bytes = slow.primary_bytes = 310000;
  EXPECT_TRUE(sparse() == 3300000);
  EXPECT_TRUE(sparse() == 3795000);
  begin_sparse();
  slow.frames = 24;
  EXPECT_TRUE(sparse() == 3300000);
  EXPECT_TRUE(sparse() == 3795000);
  slow.encoded_bytes = slow.primary_bytes = 350000;
  EXPECT_TRUE(sparse(3795000) == 4364250);
  slow.encoded_bytes = slow.primary_bytes = 405000;
  EXPECT_TRUE(sparse(4200000) == 4364250);  // Below 98%, no carry.
  EXPECT_TRUE(sparse(4364250) == 5018887);
  begin_sparse();
  slow.duration_ms = 2000;
  slow.frames = 40;
  slow.encoded_bytes = slow.primary_bytes = 620000;
  EXPECT_TRUE(policy.Tick(now += 2000, 10, slow, true, 3300000, true).cap ==
              3300000);
  VideoInterval scaled{1000, 36000, 26, 0, 35000, 0, 0, 0};
  auto small = [&](int rtt = 10) {
    return policy.Tick(now += 1000, rtt, scaled, true, 380000, true);
  };
  // No network raise, but three seconds after a cut quiet H.264 deltas
  // may use the current allocation if the retransmission queue is empty.
  policy.Reset(8000000);
  small();
  scaled.retry_bytes = 30000;
  EXPECT_TRUE(small(150).state == NetworkState::kSevere);
  scaled.retry_bytes = 0;
  EXPECT_TRUE(!small().can_refine);
  EXPECT_TRUE(!small().can_refine);
  auto early = small(42);
  EXPECT_TRUE(early.can_refine && !early.healthy && early.cap == 3300000);
  EXPECT_TRUE(!small(50).can_refine);
  scaled.retry_bytes = 1;
  EXPECT_TRUE(!small().can_refine);
}

TEST(AdaptiveVideoTest, StillDeltaQualityAndAccounting) {
  constexpr int64_t pixels = 2048 * 1080;
  EXPECT_TRUE(StillDeltaQp(51, 0, 130, pixels) == 51);
  EXPECT_TRUE(StillDeltaQp(51, 0, 150, pixels) == 45);
  EXPECT_TRUE(StillDeltaQp(51, 0, 300, pixels) == 41);
  EXPECT_TRUE(StillDeltaQp(42, 0, 300, pixels) == 36);
  EXPECT_TRUE(StillDeltaQp(32, 0, 300, pixels) == 32);
  EXPECT_TRUE(StillDeltaQp(51, 1, 300, pixels) == 51);
  // Replay a stop replacement, a budget skip and a rejected delta.
  // Never credit an ordinary key frame to the optional refinement.
  {
    const auto skipped = h264_refine_skipped.load();
    const auto rejected = h264_refine_rejected.load();
    const auto sent = h264_refine_sent.load();
    const auto bytes = h264_refine_bytes.load();
    H264Refresh stopped;
    EXPECT_TRUE(stopped.Capture(0, false, true, true, false, 1, true));
    stopped.Completed(true, 35000);
    EXPECT_TRUE(stopped.Capture(500, false, false, true, true, 1));
    stopped.Completed(false);
    EXPECT_TRUE(!stopped.Capture(510, false, false, true, true, 1));
    EXPECT_TRUE(stopped.Capture(1050, false, false, true, true, 1));
    stopped.Completed(false, 2300);
    EXPECT_TRUE(stopped.Capture(1100, false, true, true, true, 1));
    stopped.Completed(true, 32000);
    EXPECT_TRUE(stopped.Capture(1600, false, false, true, true, 1));
    stopped.Completed(true, 131313);
    EXPECT_TRUE(h264_refine_skipped.load() - skipped == 1);
    EXPECT_TRUE(h264_refine_rejected.load() - rejected == 1);
    EXPECT_TRUE(h264_refine_sent.load() - sent == 1);
    EXPECT_TRUE(h264_refine_bytes.load() - bytes == 131313);
  }
  H264Refresh refresh;
  EXPECT_TRUE(!refresh.Capture(0, false, false, true));
  EXPECT_TRUE(refresh.Capture(10, true, false, true));
  refresh.Completed(false);
  EXPECT_TRUE(refresh.Capture(40, false, false, true));
  refresh.Completed(true);
  EXPECT_TRUE(!refresh.Capture(150, false, false, true));
  EXPECT_TRUE(refresh.Capture(211, false, false, true));
  refresh.Completed(false);
  EXPECT_TRUE(refresh.Capture(245, false, false, true));
  refresh.Completed(true);
  EXPECT_TRUE(!refresh.Capture(550, false, false, true));
  EXPECT_TRUE(refresh.Capture(600, true, false, false));
  refresh.Completed(true);
  EXPECT_TRUE(!refresh.Capture(900, false, false, false));
  auto still = [&](int ms, bool changed = false, bool enabled = true,
                   uint64_t epoch = 1) {
    return refresh.Capture(ms, changed, false, true, enabled, epoch);
  };
  EXPECT_TRUE(still(1000, true) && !refresh.refining());
  refresh.Completed(true);
  EXPECT_TRUE(still(1200) && !refresh.refining());
  refresh.Completed(true);
  EXPECT_TRUE(!still(1499));
  EXPECT_TRUE(still(1500) && refresh.refining());
  refresh.Completed(false);
  EXPECT_TRUE(!still(1540));
  EXPECT_TRUE(still(1800) && refresh.refining());
  refresh.Completed(true);
  EXPECT_TRUE(still(1850, true) && !refresh.refining());
  refresh.Completed(true);
  EXPECT_TRUE(still(2050));
  refresh.Completed(true);
  EXPECT_TRUE(!still(2350, false, true, 2));
  EXPECT_TRUE(!still(2500));
  EXPECT_TRUE(still(3000, true));
  refresh.Completed(true);
  EXPECT_TRUE(still(3200));
  refresh.Completed(true);
  EXPECT_TRUE(!still(3500, false, false, 2));
  EXPECT_TRUE(!still(3800));
  // A newly created wrapper only knows the rate mode after its first frame.
  EXPECT_TRUE(still(4000, true, false));
  refresh.Completed(true);
  EXPECT_TRUE(still(4200));
  refresh.Completed(true);
  int optional = 0;
  for (int t = 4201; t < 15000; ++t) {
    if (still(t)) {
      EXPECT_TRUE(refresh.refining() && t <= 12000);
      ++optional;
      refresh.Completed(true);
    }
  }
  EXPECT_TRUE(optional == 14);
  // A replacement after an RTX burst may arrive on an empty capture.
  // Do not waste the refinement window waiting for transport recovery.
  EXPECT_TRUE(refresh.Capture(16000, false, true, true, false, 1, true));
  refresh.Completed(true);
  EXPECT_TRUE(!still(16250));
  EXPECT_TRUE(!still(20000, false, false));
  optional = 0;
  for (int t = 20500; t <= 25000; ++t) {
    if (still(t)) {
      EXPECT_TRUE(refresh.refining() && t <= 24000);
      ++optional;
      refresh.Completed(false);
    }
  }
  EXPECT_TRUE(optional == 7);
}

TEST(AdaptiveVideoTest, CommitFailureAndRestoration) {
  int attempts = 0;
  auto failed = CommitBudget(8000000, 4125000, [&](int cap) {
    EXPECT_TRUE(cap == 4125000);
    return ++attempts > 1;
  });
  EXPECT_TRUE(!failed.applied && failed.restored && attempts == 2);
  auto retry = CommitBudget(300000, 5000000, [](int) { return false; });
  EXPECT_TRUE(!retry.applied && !retry.restored && retry.limit == 300000);
  EXPECT_TRUE(CommitBudget(300000, 5000000, [](int) { return true; }).applied);
}

TEST(AdaptiveVideoTest, StillRefinementCadence) {
  StillRefiner refiner;
  for (int i = 0; i <= 300; i += 100) {
    EXPECT_TRUE(!refiner.ShouldSend(i, true, true, true, 1));
  }
  EXPECT_TRUE(!refiner.ShouldSend(599, false, true, true, 1));
  EXPECT_TRUE(refiner.ShouldSend(600, false, true, true, 1));
  EXPECT_TRUE(refiner.ShouldSend(800, false, true, true, 1));
  EXPECT_TRUE(!refiner.ShouldSend(900, false, true, true, 1));
  for (int i = 1000; i <= 1400; i += 100) {
    refiner.ShouldSend(i, true, true, true, 1);
  }
  EXPECT_TRUE(!refiner.ShouldSend(1700, false, true, true, 2));
}
