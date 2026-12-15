#include <cstdio>

#include "base/check.h"
#include "base/check_op.h"
#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/shared/video_sample.h"

namespace {
using namespace remote_desktop;

void ReplayRates() {
  EncoderRate rate;
  CHECK_EQ(rate.Update(3000), 3000);
  CHECK_EQ(rate.Update(5500), 3313);
  for (int i = 0; i < 149; ++i)
    rate.Update(5500);
  CHECK_EQ(rate.Update(5500), 5500);
  CHECK_EQ(rate.Update(4125), 4125);
  CHECK_EQ(rate.Update(2500), 2500);
  CHECK_EQ(rate.Update(300), 300);
  CHECK_EQ(rate.Update(0), 0);
  CHECK_EQ(rate.Update(-1), 0);
  CHECK_EQ(rate.Update(301), 301);
  auto regular = rate;
  for (int i = 0; i < 7; ++i) {
    regular.Update(800);
  }
  CHECK_EQ(rate.Update(800, 30), regular.Update(800));
  CHECK_EQ(rate.Update(200, 8), 200);
  rate = {};
  CHECK_EQ(rate.Update(5500), 5500);
  CHECK_EQ(rate.Update(1000000), 17313);
  const auto limits = VideoSendRates(true, "tls", 300, 0, 5500000);
  host_video_limit_bps.store(limits.maximum);
  CHECK_EQ(rate.Update(BoundedEncoderKbps(8000)), 300);
  host_video_limit_bps.store(kMaxVideoBps);
  CHECK_EQ(BoundedEncoderKbps(200), 200);
  host_video_limit_bps.store(1000);
  CHECK_EQ(BoundedEncoderKbps(3000), 1);
  host_video_limit_bps.store(kMaxVideoBps);
  rate = {};
  CHECK_EQ(rate.Update(4000), 4000);
  CHECK_EQ(rate.Update(4600), 4075);  // Even a 15% increase makes progress.
  for (int i = 0; i < 150; ++i)
    rate.Update(4600);
  CHECK_EQ(rate.Update(4600), 4600);
}

void ReplayIntervals() {
  VideoIntervals intervals;
  VideoReading sample;
  sample.route = 1;
  sample.streams["first"] = {100, 40, 3, 2};
  sample.streams["second"] = {200, 10, 1, 0};
  CHECK(!intervals.Push(sample));
  sample.time_ms = 1000;
  sample.encoded = {0, 900, 30, 1};
  sample.streams["first"] = {600, 140, 6, 2};
  sample.streams["second"] = {700, 10, 2, 1};
  auto delta = intervals.Push(sample);
  CHECK(delta);
  CHECK_EQ(delta->duration_ms, 1000);
  CHECK_EQ(delta->primary_bytes, 900u);
  CHECK_EQ(delta->retry_bytes, 100u);
  CHECK_EQ(delta->nack, 4u);
  CHECK_EQ(delta->pli, 1u);
  CHECK_EQ(delta->keys, 1u);
  CHECK_EQ(delta->encoded_bytes, 900u);
  // Out-of-order data must not overwrite the last good reading.
  sample.time_ms = 900;
  sample.streams["first"].payload = 800;
  CHECK(!intervals.Push(sample));
  sample.time_ms = 2000;
  delta = intervals.Push(sample);
  CHECK(delta && delta->primary_bytes == 200u);
  sample.time_ms += 1000;
  delta = intervals.Push(sample);
  CHECK(delta && delta->primary_bytes == 0u);  // Idle.
  sample.time_ms += 1000;
  ++sample.route;
  CHECK(!intervals.Push(sample));
  sample.time_ms += 1000;
  ++sample.encoded.generation;
  CHECK(!intervals.Push(sample));
  sample.time_ms += 1000;
  sample.streams["first"].payload = 450;
  sample.streams["second"].payload += 1000;
  CHECK(!intervals.Push(sample));  // A reset hidden by another stream.
  sample.time_ms += 1000;
  sample.streams["first"].retransmitted += 1;
  CHECK(!intervals.Push(sample));  // RTX exceeds total bytes.
  sample.time_ms += 1000;
  sample.streams.erase("second");
  CHECK(!intervals.Push(sample));
  sample.time_ms += 4000;
  CHECK(!intervals.Push(sample));
  sample.time_ms += 1000;
  CHECK(intervals.Push(sample));
  sample.streams.clear();
  CHECK(!intervals.Push(sample));
  sample.time_ms += 1000;
  sample.streams["first"] = {};
  CHECK(!intervals.Push(sample));
}
}  // namespace

int main() {
  ReplayRates();
  ReplayIntervals();
  std::puts("PASS fixed rates, multiple streams, RTX, resets and idle samples");
}
