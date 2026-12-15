#include "remote_desktop/shared/adaptive_video.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>

using namespace remote_desktop;
#define EXPECT(expr)                                                    \
  do {                                                                  \
    if (!(expr)) {                                                      \
      std::fprintf(stderr, "test failed at %d: %s\n", __LINE__, #expr); \
      std::abort();                                                     \
    }                                                                   \
  } while (false)

int main(int argc, char**) {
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
  for (auto bad : {"", "1,3", "0,1,0", "1,7,0", "1,3,1", "2,-1,0",
                   "1,3,100000001", "1,3,0,", "1,3,0,0", "4294967296,3,0"}) {
    EXPECT(!Downlink::Parse(bad));
  }
  for (auto proto : {"tcp", "tls", "ssltcp"}) {
    Downlink link{3, PathOf(true, proto), 5500000};
    auto p = Downlink::Parse(link.Serialize());
    EXPECT(p && p->limit == 5500000 && StreamRelay(p->path));
    EXPECT(!StreamRelay(PathOf(false, proto)));
  }
  EXPECT(PixelBudget(1280, 720, 30) == 4000000);
  EXPECT(PixelBudget(1920, 1080, 30) == 8000000);
  EXPECT(PixelBudget(2560, 1440, 15) == 6000000);
  EXPECT(PixelBudget(4096, 2160, 30) == 20000000);
  EXPECT(PixelBudget(1600, 900, 30) > 4000000 &&
         PixelBudget(1600, 900, 30) < 8000000);
  policy.Reset(8000000);
  int64_t now = 0;
  VideoInterval s{1000, 0, 30, 0, 1000000, 0, 0, 0};
  auto tick = [&](int rtt = 10, bool motion = true) {
    return policy.Tick(now += 1000, rtt, s, motion);
  };
  for (int i = 0; i < 10; ++i) {
    EXPECT(tick(10, false).cap == 5500000);
  }
  for (int i = 0; i < 5; ++i) {
    EXPECT(tick(80).cap == 5500000);
  }
  s.keys = 1;
  EXPECT(tick().cap == 5500000);
  s.keys = 0;
  for (int expected : {6325000, 7273750, 8000000}) {
    for (int i = 0; i < 4; i++) {
      EXPECT(tick().cap < expected);
    }
    EXPECT(tick().cap == expected);
  }
  s.retry_bytes = 120000;
  EXPECT(tick(110).cap == 4800000);
  EXPECT(tick(110).cap == 4800000);
  s.retry_bytes = 40000;
  EXPECT(tick(61).cap == 3600000);
  s.retry_bytes = 0;
  for (int i = 0; i < 14; ++i) {
    EXPECT(tick().cap == 3600000);
  }
  EXPECT(tick().cap == 4140000);
  EXPECT(policy.Bound(2764800) == 2764800);
  EXPECT(policy.Bound(6220800) == 2764800);
  for (int i = 0; i < 35; i++) {
    tick();
  }
  EXPECT(policy.cap() == 6220800);
  for (int i = 0; i < 3; ++i) {
    policy.Tick(now += 1000, std::nullopt, std::nullopt, false);
  }
  EXPECT(policy.cap() == 5500000);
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
    EXPECT(limited(5500000) == 5500000);
  }
  s.retry_bytes = 200000;
  EXPECT(tick(120).cap == 3300000);
  s.retry_bytes = 0;
  for (int i = 0; i < 14; ++i) {
    EXPECT(limited(3300000) == 3300000);
  }
  for (int i = 0; i < 6; ++i) {
    EXPECT(limited(std::nullopt) == 3300000);
  }
  for (int i = 0; i < 6; ++i) {
    EXPECT(limited(3000000) == 3300000);
    EXPECT(limited(3300000, false) == 3300000);
    EXPECT(limited(3300000, true, false) == 3300000);
    EXPECT(tick(10, false).cap == 3300000);
  }
  for (int expected : {3795000, 4364250, 5018887, 5500000}) {
    const int before = policy.cap();
    for (int i = 0; i < 4; ++i) {
      EXPECT(limited(before) == before);
    }
    EXPECT(limited(before) == expected);
  }
  for (int i = 0; i < 8; ++i) {
    EXPECT(limited(5500000) == 5500000);
  }
  // A rising estimate can unlock only the first step after a real cut.
  // Neither a flat estimate nor the pacer alone counts as recovery.
  NetworkPolicy ramp;
  ramp.Reset(8000000);
  ramp.Tick(0, 10, s, true);
  s.retry_bytes = 200000;
  EXPECT(ramp.Tick(1000, 120, s, true).cap == 3300000);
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
    EXPECT(rising(2400000) == 3300000);
  }
  EXPECT(rising(2450000) == 3300000);
  EXPECT(rising(2500000) == 3300000);
  EXPECT(rising(2650000, false) == 3300000);
  EXPECT(rising(2700000) == 3300000);
  EXPECT(rising(2750000) == 3300000);
  EXPECT(rising(2800000, true, 1) == 3300000);
  EXPECT(rising(2650000) == 3300000);
  EXPECT(rising(2700000) == 3300000);
  EXPECT(rising(2750000) == 3300000);
  EXPECT(rising(2800000) == 3300000);
  EXPECT(rising(2850000) == 3795000);
  for (int i = 0; i < 5; ++i) {
    EXPECT(rising(3050000 + i * 50000) == 3795000);
  }
  // A three-second shallow ramp can still be a constrained link. Two
  // sustained large gains across the 95% boundary are different evidence.
  ramp.Reset(8000000);
  ramp.Tick(now += 1000, 10, s, true);
  s.retry_bytes = 200000;
  EXPECT(ramp.Tick(now += 1000, 120, s, true).cap == 3300000);
  s.retry_bytes = 0;
  for (int i = 0; i < 10; ++i) {
    EXPECT(rising(2500000) == 3300000);
  }
  // A whole ramp delivering only 68% cannot trigger the early step.
  for (int rate : {2200000, 2400000, 2700000, 2900000, 3100000}) {
    EXPECT(rising(rate, true, 0, 68) == 3300000);
  }
  EXPECT(rising(2681000) == 3300000);
  EXPECT(rising(2727000) == 3300000);
  EXPECT(rising(2760000) == 3300000);
  EXPECT(rising(2450000) == 3300000);
  EXPECT(rising(2800000, true, 0, 68) == 3300000);
  EXPECT(rising(3150000) == 3795000);
  // Tightening a hard limit cancels any recovery above it, even when
  // the original viewport returns. A new path also forgets the old cut.
  s.retry_bytes = 200000;
  EXPECT(tick(120).cap == 3300000);
  s.retry_bytes = 0;
  EXPECT(policy.Bound(3500000) == 3300000);
  for (int i = 0; i < 15; ++i) {
    limited(3300000);
  }
  EXPECT(policy.cap() == 3500000);
  policy.Bound(8000000);
  for (int i = 0; i < 6; ++i) {
    EXPECT(limited(3500000) == 3500000);
  }
  s.retry_bytes = 200000;
  EXPECT(tick(120).cap == 2100000);
  s.retry_bytes = 0;
  policy.Reset(8000000);
  policy.Bound(3300000);
  policy.Bound(8000000);
  for (int i = 0; i < 6; ++i) {
    EXPECT(limited(3300000) == 3300000);
  }
  policy.Reset(300000);
  for (int i = 0; i < 10; i++) {
    EXPECT(tick().cap == 300000);
  }
  s.retry_bytes = 250000;
  EXPECT(tick(130).cap == 300000);
  // Removing a low ceiling must not make a congestion response raise it.
  EXPECT(policy.Bound(8000000) == 300000);
  tick(130);
  EXPECT(tick(130).cap == 300000);
  policy.Reset(12000000);
  s.retry_bytes = 0;
  for (int i = 0; i < 4; ++i) {
    tick();
  }
  now += 4000;
  EXPECT(tick().cap == 5500000);
  policy.Reset(12000000);
  s.retry_bytes = 0;
  s.pli = 1;
  tick();
  s.retry_bytes = 30000;
  EXPECT(tick().state == NetworkState::kSevere);
  policy.Reset(12000000);
  EXPECT(policy.cap() == 5500000);
  // The desktop is scrolling but the encoder is starved. A keyframe,
  // idle source, isolated PLI or a few retry packets cannot force a cut.
  VideoInterval blocked{1000, 0, 0, 0, 75384, 189806, 0, 0};
  auto stall = [&](int rtt, bool capture = true) {
    return policy.Tick(now += 1000, rtt, blocked, false, 5500000, capture);
  };
  EXPECT(stall(10).state == NetworkState::kHold);
  EXPECT(stall(208, false).state == NetworkState::kIdle);
  blocked.frames = blocked.keys = 1;
  EXPECT(stall(208).state == NetworkState::kHold);
  blocked.frames = blocked.keys = 0;
  blocked.pli = 2;
  EXPECT(stall(10).state == NetworkState::kHold);
  blocked.primary_bytes = 1000;
  blocked.retry_bytes = 2000;
  EXPECT(stall(208).state == NetworkState::kHold);
  blocked = {1000, 0, 0, 0, 75384, 189806, 0, 0};
  EXPECT(stall(208).state == NetworkState::kSevere);
  EXPECT(policy.cap() == 3300000);
  // A real 4K Host trace: two deltas during RTX-only delivery, then one
  // small delta and a stale RTT. This is still the same stalled queue.
  VideoInterval trickle{1000, 25851, 2, 0, 0, 80368, 0, 0};
  EXPECT(policy.Tick(now += 1000, 356, trickle, true, {}, true).cap == 3300000);
  trickle = {1000, 21163, 1, 0, 22890, 46458, 0, 0};
  EXPECT(policy.Tick(now += 1000, 356, trickle, true, {}, true).cap == 3300000);
  for (int i = 0; i < 4; ++i) {
    EXPECT(stall(208).cap == 3300000);
  }
  blocked = {1000, 0, 0, 0, 1000000, 0, 0, 0};
  for (int i = 0; i < 20; ++i) {
    auto d = stall(10);
    EXPECT(!d.healthy && d.cap == 3300000);
  }
  // New delta output re-arms the cut. Moderate pressure takes two samples.
  s.pli = s.retry_bytes = 0;
  EXPECT(tick().cap == 3300000);
  blocked.retry_bytes = 40000;
  EXPECT(stall(70).cap == 3300000);
  EXPECT(stall(70).state == NetworkState::kCongested);
  EXPECT(policy.cap() == 2475000);
  // Sustained delivery under fresh pressure can still trigger another cut.
  VideoInterval loaded{1000, 300000, 20, 0, 300000, 100000, 0, 0};
  EXPECT(policy.Tick(now += 1000, 130, loaded, true, {}, true).cap == 2475000);
  EXPECT(policy.Tick(now += 1000, 130, loaded, true, {}, true).cap == 1485000);
  policy.Reset(12000000);
  EXPECT(stall(10).cap == 5500000);
  blocked.primary_bytes = blocked.retry_bytes = 0;
  EXPECT(stall(208).state == NetworkState::kMissing);
  // A congested stream producing just two frames per second. The frame
  // and its packets need not land in the same network sample.
  auto begin_sparse = [&]() {
    policy.Reset(8000000);
    VideoInterval baseline{1000, 600000, 27, 0, 600000, 0, 0, 0};
    policy.Tick(now += 1000, 10, baseline, true);
    baseline.retry_bytes = 200000;
    EXPECT(policy.Tick(now += 1000, 130, baseline, true).cap == 3300000);
    baseline.retry_bytes = 0;
    for (int i = 0; i < 10; ++i) {
      EXPECT(policy.Tick(now += 1000, 10, baseline, true).cap == 3300000);
    }
  };
  VideoInterval slow{1000, 240000, 2, 0, 160000, 0, 0, 0};
  auto sparse = [&](int available = 3300000, bool capture = true) {
    std::swap(slow.encoded_bytes, slow.primary_bytes);
    return policy.Tick(now += 1000, 10, slow, true, available, capture).cap;
  };
  begin_sparse();
  for (int i = 0; i < 6; ++i) {
    EXPECT(sparse(3000000) == 3300000);
  }
  for (int i = 0; i < 6; ++i) {
    EXPECT(sparse(3300000, false) == 3300000);
  }
  for (int i = 0; i < 4; ++i) {
    EXPECT(sparse() == 3300000);
  }
  slow.keys = 1;
  EXPECT(sparse() == 3300000);
  slow.keys = 0;
  for (int i = 0; i < 4; ++i) {
    EXPECT(sparse() == 3300000);
  }
  EXPECT(sparse() == 3795000);
  begin_sparse();
  slow.encoded_bytes = slow.primary_bytes = 170000;
  for (int i = 0; i < 10; ++i) {
    EXPECT(sparse() == 3300000);  // Less than 45% over the window.
  }
  slow.encoded_bytes = 0;
  slow.primary_bytes = 250000;
  for (int i = 0; i < 6; ++i) {
    EXPECT(sparse() == 3300000);  // Never count a queue draining alone.
  }
  begin_sparse();
  EXPECT(policy.Bound(2000000, true) == 2000000);
  for (int i = 0; i < 6; ++i) {
    EXPECT(limited(2000000) == 2000000);
  }
  EXPECT(policy.Bound(8000000) == 2000000);
  for (int i = 0; i < 5; ++i) {
    limited(2000000);
  }
  EXPECT(policy.cap() == 2300000);
  policy.Reset(8000000);
  EXPECT(policy.Bound(2100000, true) == 2100000);
  EXPECT(policy.Bound(8000000) == 2100000);
  for (int i = 0; i < 5; ++i) {
    limited(2100000);
  }
  EXPECT(policy.cap() == 2415000);
  // At normal fps, a low interval between large frames must not reset
  // five seconds of sustained 70% production and delivery.
  begin_sparse();
  slow.frames = 25;
  slow.encoded_bytes = slow.primary_bytes = 230000;
  for (int i = 0; i < 5; ++i) {
    EXPECT(sparse() == 3300000);  // 56% is insufficient at normal fps.
  }
  for (int i = 0; i < 5; ++i) {
    slow.encoded_bytes = slow.primary_bytes = i % 2 ? 270000 : 320000;
    EXPECT(sparse() == (i == 4 ? 3795000 : 3300000));
  }
  // A busy visible stream returning to a known cap can take the short
  // window. Retries, a low frame rate, weak delivery or a key interrupt it.
  begin_sparse();
  slow.encoded_bytes = slow.primary_bytes = 310000;
  EXPECT(sparse() == 3300000);
  slow.retry_bytes = 100;
  EXPECT(sparse() == 3300000);
  slow.retry_bytes = 0;
  slow.frames = 14;
  EXPECT(sparse() == 3300000);
  slow.keys = 1;
  EXPECT(sparse() == 3300000);
  slow.keys = 0;
  slow.frames = 15;
  EXPECT(sparse() == 3300000);
  slow.encoded_bytes = 10000;
  EXPECT(sparse() == 3300000);
  slow.encoded_bytes = slow.primary_bytes = 310000;
  EXPECT(sparse() == 3300000);
  EXPECT(sparse() == 3795000);
  begin_sparse();
  // The last two samples may also straddle a five-second boundary.
  slow.encoded_bytes = slow.primary_bytes = 100000;
  for (int i = 0; i < 3; ++i) {
    EXPECT(sparse() == 3300000);
  }
  slow.encoded_bytes = slow.primary_bytes = 310000;
  EXPECT(sparse() == 3300000);
  EXPECT(sparse() == 3795000);
  begin_sparse();
  slow.frames = 24;
  EXPECT(sparse() == 3300000);
  EXPECT(sparse() == 3795000);
  slow.encoded_bytes = slow.primary_bytes = 350000;
  EXPECT(sparse(3795000) == 4364250);
  slow.encoded_bytes = slow.primary_bytes = 405000;
  EXPECT(sparse(4200000) == 4364250);  // Below 98%, no carry.
  EXPECT(sparse(4364250) == 5018887);
  begin_sparse();
  slow.duration_ms = 2000;
  slow.frames = 40;
  slow.encoded_bytes = slow.primary_bytes = 620000;
  EXPECT(policy.Tick(now += 2000, 10, slow, true, 3300000, true).cap ==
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
  EXPECT(small(150).state == NetworkState::kSevere);
  scaled.retry_bytes = 0;
  EXPECT(!small().can_refine);
  EXPECT(!small().can_refine);
  auto early = small(42);
  EXPECT(early.can_refine && !early.healthy && early.cap == 3300000);
  EXPECT(!small(50).can_refine);
  scaled.retry_bytes = 1;
  EXPECT(!small().can_refine);
  constexpr int64_t pixels = 2048 * 1080;
  EXPECT(StillDeltaQp(51, 0, 130, pixels) == 51);
  EXPECT(StillDeltaQp(51, 0, 150, pixels) == 45);
  EXPECT(StillDeltaQp(51, 0, 300, pixels) == 41);
  EXPECT(StillDeltaQp(42, 0, 300, pixels) == 36);
  EXPECT(StillDeltaQp(32, 0, 300, pixels) == 32);
  EXPECT(StillDeltaQp(51, 1, 300, pixels) == 51);
  H264Refresh refresh;
  EXPECT(!refresh.Capture(0, false, false, true));
  EXPECT(refresh.Capture(10, true, false, true));
  refresh.Completed(false);
  EXPECT(refresh.Capture(40, false, false, true));
  refresh.Completed(true);
  EXPECT(!refresh.Capture(150, false, false, true));
  EXPECT(refresh.Capture(211, false, false, true));
  refresh.Completed(false);
  EXPECT(refresh.Capture(245, false, false, true));
  refresh.Completed(true);
  EXPECT(!refresh.Capture(550, false, false, true));
  EXPECT(refresh.Capture(600, true, false, false));
  refresh.Completed(true);
  EXPECT(!refresh.Capture(900, false, false, false));
  auto still = [&](int ms, bool changed = false, bool enabled = true,
                   uint64_t epoch = 1) {
    return refresh.Capture(ms, changed, false, true, enabled, epoch);
  };
  EXPECT(still(1000, true) && !refresh.refining());
  refresh.Completed(true);
  EXPECT(still(1200) && !refresh.refining());
  refresh.Completed(true);
  EXPECT(!still(1499));
  EXPECT(still(1500) && refresh.refining());
  refresh.Completed(false);
  EXPECT(!still(1540));
  EXPECT(still(1800) && refresh.refining());
  refresh.Completed(true);
  EXPECT(still(1850, true) && !refresh.refining());
  refresh.Completed(true);
  EXPECT(still(2050));
  refresh.Completed(true);
  EXPECT(!still(2350, false, true, 2));
  EXPECT(!still(2500));
  EXPECT(still(3000, true));
  refresh.Completed(true);
  EXPECT(still(3200));
  refresh.Completed(true);
  EXPECT(!still(3500, false, false, 2));
  EXPECT(!still(3800));
  // A newly created wrapper only knows the rate mode after its first frame.
  EXPECT(still(4000, true, false));
  refresh.Completed(true);
  EXPECT(still(4200));
  refresh.Completed(true);
  int optional = 0;
  for (int t = 4201; t < 15000; ++t) {
    if (still(t)) {
      EXPECT(refresh.refining() && t <= 12000);
      ++optional;
      refresh.Completed(true);
    }
  }
  EXPECT(optional == 14);
  // A replacement after an RTX burst may arrive on an empty capture.
  // Do not waste the refinement window waiting for transport recovery.
  EXPECT(refresh.Capture(16000, false, true, true, false, 1, true));
  refresh.Completed(true);
  EXPECT(!still(16250));
  EXPECT(!still(20000, false, false));
  optional = 0;
  for (int t = 20500; t <= 25000; ++t) {
    if (still(t)) {
      EXPECT(refresh.refining() && t <= 24000);
      ++optional;
      refresh.Completed(false);
    }
  }
  EXPECT(optional == 7);
  int attempts = 0;
  auto failed = CommitBudget(8000000, 4125000, [&](int cap) {
    EXPECT(cap == 4125000);
    return ++attempts > 1;
  });
  EXPECT(!failed.applied && failed.restored && attempts == 2);
  auto retry = CommitBudget(300000, 5000000, [](int) { return false; });
  EXPECT(!retry.applied && !retry.restored && retry.limit == 300000);
  EXPECT(CommitBudget(300000, 5000000, [](int) { return true; }).applied);
  StillRefiner refiner;
  for (int i = 0; i <= 300; i += 100) {
    EXPECT(!refiner.ShouldSend(i, true, true, true, 1));
  }
  EXPECT(!refiner.ShouldSend(599, false, true, true, 1));
  EXPECT(refiner.ShouldSend(600, false, true, true, 1));
  EXPECT(refiner.ShouldSend(800, false, true, true, 1));
  EXPECT(!refiner.ShouldSend(900, false, true, true, 1));
  for (int i = 1000; i <= 1400; i += 100) {
    refiner.ShouldSend(i, true, true, true, 1);
  }
  EXPECT(!refiner.ShouldSend(1700, false, true, true, 2));
  std::puts(
      "PASS route, limits, cooldown, demand, loss, gaps and bounded "
      "refinement");
}
