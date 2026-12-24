#include <cstdio>
#include <memory>
#include <utility>
#include "testing/gtest/include/gtest/gtest.h"

#include "base/at_exit.h"
#include "remote_desktop/shared/video_measurements.h"
#include "remote_desktop/viewer/win/video_feedback.h"
#include "third_party/webrtc/api/stats/rtc_stats_report.h"
#include "third_party/webrtc/api/stats/rtcstats_objects.h"
#include "third_party/webrtc/api/units/timestamp.h"

namespace remote_desktop {
class ViewerFeedbackTest {
 public:
  static void Verify() {
    ViewerFeedback receiver;
    receiver.track_ = "track";
    receiver.route_ = 2;
    receiver.stream_ = 1;
    receiver.visible_ = true;
    receiver.mode_ = Quality::kDetail;
    auto now = base::TimeTicks::Now();
    auto report = [&](int id, int n, bool missing = false, int ms = 1000) {
      now += base::Milliseconds(ms);
      auto timestamp = webrtc::Timestamp::Millis(n * 1000);
      auto rtc = webrtc::RTCStatsReport::Create(timestamp);
      auto video = std::make_unique<webrtc::RTCInboundRtpStreamStats>(
          "inbound", timestamp);
      video->kind = "video";
      video->ssrc = id;
      video->frames_received = n * 30;
      video->frames_decoded = n * 25;
      video->pli_count = 0;
      if (!missing) {
        video->total_decode_time = n * .25;
      }
      rtc->AddStats(std::move(video));
      return receiver.ReadReport(*rtc, now);
    };
    EXPECT_TRUE(!report(45, 0));
    auto& measured = VideoMeasurements::Get();
    for (int i = 0; i < 28; ++i) {
      measured.Decode(45, false, i == 0, false);
      measured.Decode(47, true, true, true);
      if (i < 20) {
        measured.Present(5500, 2);
      }
    }
    auto frame = report(45, 1);
    EXPECT_TRUE(frame && frame->route == 2 && frame->stream == 1 &&
                frame->sequence == 1);
    EXPECT_TRUE(frame->visible && frame->quality == Quality::kDetail);
    EXPECT_TRUE(frame->complete == 30 && frame->submitted == 28 &&
                frame->decoded == 25);
    EXPECT_TRUE(frame->painted == 20 && frame->paint_us == 5500 &&
                frame->renderer == 2);
    EXPECT_TRUE(frame->decode_us == 10000 && frame->errors == 0 &&
                frame->no_output == 1);
    EXPECT_TRUE(VideoFeedback::Parse(frame->Serialize()));
    EXPECT_TRUE(!receiver.QualityChange("track", 2, true, Quality::kDetail));
    EXPECT_TRUE(!receiver.QualityChange("other", 2, true, Quality::kNative));
    EXPECT_TRUE(!receiver.QualityChange("track", 3, true, Quality::kNative));
    EXPECT_TRUE(!receiver.QualityChange("track", 2, false, Quality::kNative));
    EXPECT_TRUE(receiver.QualityChange("track", 2, true, Quality::kNative) ==
                "2,1,1,3");
    receiver.interrupted_ = true;
    EXPECT_TRUE(!receiver.QualityChange("track", 2, true, Quality::kNative));
    frame = report(45, 2);
    EXPECT_TRUE(frame && !frame->visible && !frame->painted &&
                !frame->submitted);
    EXPECT_TRUE(!report(45, 3, true));
    EXPECT_TRUE(!report(45, 0));
    EXPECT_TRUE(!report(47, 0));
    measured.Decode(45, true, true, false);
    measured.Decode(47, true, false, true);
    frame = report(47, 1);
    EXPECT_TRUE(frame && frame->stream == 2 && frame->sequence == 3);
    EXPECT_TRUE(frame->submitted == 1 && frame->errors == 1 &&
                frame->fallbacks == 1);
    receiver.mode_ = Quality::kNative;
    frame = report(47, 2, false, 800);
    EXPECT_TRUE(frame && frame->quality == Quality::kNative &&
                frame->duration_ms == 800 &&
                VideoFeedback::Parse(frame->Serialize()));
    EXPECT_TRUE(!report(47, 3, false, 799));
    receiver.Reset();
    EXPECT_TRUE(!report(47, 2));
  }
};
}  // namespace remote_desktop

TEST(ViewerFeedbackTest, FrameAndDecodeFeedback) {
  base::AtExitManager exit;
  remote_desktop::ViewerFeedbackTest::Verify();
  puts(
      "PASS WebRTC receiver deltas, selected SSRC, hidden windows, missing "
      "stats, reset and decoder fallback");
}
