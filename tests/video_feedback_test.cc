#include "remote_desktop/shared/video_feedback.h"

#include <cstdio>
#include <cstdlib>

#include "testing/gtest/include/gtest/gtest.h"

using namespace remote_desktop;

TEST(VideoFeedbackTest, DevicePolicy) {
  DevicePolicy policy;
  VideoFeedback f =
      *VideoFeedback::Parse("1,1,1,1000,1,0,30,30,30,30,9000,4000,0,0,0,0,1");
  HostLoad h{true, true, 30, 6000, 1000, 13000};
  DeviceOptions options{true, true, true};
  int64_t now = 0;
  auto tick = [&](int count = 1) {
    while (count-- > 0) {
      now += 1000;
      auto parsed = VideoFeedback::Parse(f.Serialize());
      EXPECT_TRUE(parsed && parsed->Serialize() == f.Serialize());
      EXPECT_TRUE(policy.Push(now, 1, *parsed, h, options));
      ++f.sequence;
    }
  };
  EXPECT_TRUE(!VideoFeedback::Parse(f.Serialize() + ",0"));
  EXPECT_TRUE(
      !VideoFeedback::Parse("1,1,1,1000,1,9,30,30,30,30,1,2,0,0,0,0,1"));
  EXPECT_TRUE(
      !VideoFeedback::Parse("1,1,1,1000,1,0,99999,30,30,30,1,2,0,0,0,0,1"));
  EXPECT_TRUE(
      !VideoFeedback::Parse("1,1,1,1000,1,0,30,30,30,30,1,2,0,0,0,0,-1"));
  DevicePolicy native;
  DeviceOptions large{true, true, true, true};
  EXPECT_TRUE(native.Push(1000, 1, f, h, large));
  EXPECT_TRUE(!native.SelectQuality(1050, 2, Quality::kNative, large));
  EXPECT_TRUE(!native.SelectQuality(1050, 1, Quality::kNative, {}));
  EXPECT_TRUE(native.SelectQuality(1050, 1, Quality::kNative, large));
  EXPECT_TRUE(!native.SelectQuality(1100, 1, Quality::kSmooth, large));
  EXPECT_TRUE(native.tuning().fps == 24 &&
              native.tuning().scale_percent == 100);
  EXPECT_TRUE(native.Expired(4001));
  EXPECT_TRUE(!native.SelectQuality(4001, 1, Quality::kSmooth, large));
  auto fast = f;
  fast.quality = Quality::kNative;
  for (int i = 0; i < 16; ++i) {
    ++fast.sequence;
    EXPECT_TRUE(native.Push(5000 + i * 1000, 1, fast, h, large));
  }
  EXPECT_TRUE(native.tuning().fps == 30);
  DevicePolicy fallback;
  EXPECT_TRUE(fallback.Push(1000, 1, fast, h, large));
  EXPECT_TRUE(fallback.tuning().fps == 24);
  EXPECT_TRUE(!policy.Push(100, 2, f, h, options));
  tick();
  EXPECT_TRUE(!policy.Push(now + 100, 1, f, h, options));
  auto old = f;
  old.sequence = 1;
  EXPECT_TRUE(!policy.Push(now + 1000, 1, old, h, options));
  f.submitted = f.decoded = f.painted = 10;
  f.decode_us = 80000;
  tick(5);
  EXPECT_TRUE(policy.tuning().fps == 30);
  f.submitted = 30;
  f.visible = false;
  tick(5);
  f.visible = true;
  f.fallbacks = 1;
  tick(5);
  f.fallbacks = 0;
  h.moving = false;
  tick(5);
  h.moving = true;
  h.stable = false;
  tick(5);
  h.stable = true;
  tick(2);
  EXPECT_TRUE(policy.tuning().fps == 30);
  now += 4000;
  EXPECT_TRUE(policy.Expired(now));
  tick(3);
  EXPECT_TRUE(policy.tuning().fps == 30);
  tick();
  EXPECT_TRUE(policy.tuning().fps == 24);
  tick(3);
  EXPECT_TRUE(policy.tuning().fps == 15);
  tick(3);
  EXPECT_TRUE(policy.tuning().scale_percent == 75);
  f.decode_us = 8000;
  f.painted = f.decoded = 30;
  tick(14);
  EXPECT_TRUE(policy.tuning().scale_percent == 75);
  tick();
  EXPECT_TRUE(policy.tuning().scale_percent == 100 &&
              policy.tuning().fps == 15);
  tick(30);
  EXPECT_TRUE(policy.tuning().fps == 30);
  f.painted = 15;
  f.paint_us = 48000;
  tick(2);
  ++f.stream;
  tick(2);
  old = f;
  old.stream = 1;
  EXPECT_TRUE(!policy.Push(now + 1000, 1, old, h, options));
  EXPECT_TRUE(policy.tuning().fps == 30);
  tick(2);
  EXPECT_TRUE(policy.tuning().fps == 24);
  f.quality = Quality::kSmooth;
  tick(4);
  EXPECT_TRUE(policy.tuning().scale_percent == 75 && policy.tuning().fps == 30);
  f.quality = Quality::kNative;
  f.paint_us = 100000;
  tick(12);
  EXPECT_TRUE(policy.tuning().scale_percent == 100 &&
              policy.tuning().fps == 15);
  // A native 4K rate-control stall can produce 4 fps even though the
  // encoder still completes a frame in 44 ms. Keep its 24 fps target.
  ++f.stream;
  f.quality = Quality::kAuto;
  tick();
  f.quality = Quality::kNative;
  f.painted = 30;
  f.paint_us = 4000;
  h.encoded_fps = 4;
  h.encode_us = 44000;
  tick(4);
  EXPECT_TRUE(policy.tuning().fps == 24);
  h.encode_us = 52000;
  tick(6);
  EXPECT_TRUE(policy.tuning().fps == 24);
  h.encode_us = 53000;
  tick(3);
  EXPECT_TRUE(policy.tuning().fps == 15);
  h.encode_us = 13000;
  f.quality = Quality::kDetail;
  f.paint_us = 4000;
  f.painted = 30;
  h.capture_us = 45000;
  h.encoded_fps = 12;
  tick(4);
  EXPECT_TRUE(policy.tuning().fps == 24 &&
              policy.tuning().scale_percent == 100);
  // 20 frames in 1005 ms is above 19.2 fps. Truncating to 19 caused a
  // false 24 -> 15 step while scrolling a native 4K desktop.
  h.encoded_fps = 20000.0 / 1005;
  tick(4);
  EXPECT_TRUE(policy.tuning().fps == 24);
  h.encoded_fps = 12;
  h.capture_us = 90000;
  tick(6);
  // Exactly 80% (12/15) is not overload. Below that, Detail may shrink
  // once, but never as far as Auto or Smooth.
  EXPECT_TRUE(policy.tuning().fps == 15 &&
              policy.tuning().scale_percent == 100);
  h.encoded_fps = 11;
  tick(12);
  EXPECT_TRUE(policy.tuning().fps == 15 && policy.tuning().scale_percent == 75);
  f.quality = Quality::kAuto;
  tick();
  options = {};
  tick(8);
  EXPECT_TRUE(policy.tuning() == VideoTuning{});
  f.quality = Quality::kNative;
  EXPECT_TRUE(!policy.Push(now + 1000, 1, f, h, options));
}
