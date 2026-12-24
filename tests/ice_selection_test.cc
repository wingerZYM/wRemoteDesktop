#include "remote_desktop/shared/ice_selection.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/test/test_timeouts.h"
#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/shared/video_stats_sampler.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/stats/rtc_stats_collector_callback.h"
#include "third_party/webrtc/api/test/mock_peerconnectioninterface.h"

namespace remote_desktop {
namespace {

// Match the trickle-ICE race seen on both roles. Only the selected pair can
// supply a correction, even when the report contains another TURN candidate.
auto Report(uint32_t changes,
            std::string remote_type,
            bool ambiguous = false,
            bool missing = false,
            std::string local_type = "host") {
  const auto timestamp = webrtc::Timestamp::Millis(1500);
  auto report = webrtc::RTCStatsReport::Create(timestamp);
  auto transport =
      std::make_unique<webrtc::RTCTransportStats>("bundle", timestamp);
  transport->selected_candidate_pair_id = "selected";
  transport->selected_candidate_pair_changes = changes;
  report->AddStats(std::move(transport));
  if (ambiguous) {
    report->AddStats(
        std::make_unique<webrtc::RTCTransportStats>("other", timestamp));
  }
  auto pair =
      std::make_unique<webrtc::RTCIceCandidatePairStats>("selected", timestamp);
  pair->transport_id = "bundle";
  pair->state = "succeeded";
  pair->local_candidate_id = "local";
  pair->remote_candidate_id = "remote";
  report->AddStats(std::move(pair));
  auto local =
      std::make_unique<webrtc::RTCLocalIceCandidateStats>("local", timestamp);
  local->candidate_type = std::move(local_type);
  local->transport_id = "bundle";
  report->AddStats(std::move(local));
  auto remote = std::make_unique<webrtc::RTCRemoteIceCandidateStats>(
      missing ? "unselected" : "remote", timestamp);
  remote->candidate_type = std::move(remote_type);
  remote->transport_id = "bundle";
  report->AddStats(std::move(remote));
  return report;
}

TEST(IceSelectionTest, ResolveOnlyTheSelectedPair) {
  for (const char* type : {"relay", "host", "srflx"}) {
    EXPECT_EQ(ResolvedRemoteCandidate(*Report(1, type), 1, "host"), type);
  }
  EXPECT_FALSE(ResolvedRemoteCandidate(*Report(1, "prflx"), 1, "host"));
  EXPECT_FALSE(ResolvedRemoteCandidate(*Report(1, "private"), 1, "host"));
  EXPECT_FALSE(ResolvedRemoteCandidate(*Report(1, "relay"), 2, "host"));
  EXPECT_FALSE(ResolvedRemoteCandidate(*Report(1, "relay"), 1, "relay"));
  EXPECT_FALSE(ResolvedRemoteCandidate(*Report(1, "relay", true), 1, "host"));
  EXPECT_FALSE(
      ResolvedRemoteCandidate(*Report(1, "relay", false, true), 1, "host"));
}

class RouteTransitionTest : public testing::Test {
 protected:
  void SetUp() override { diagnostics::Begin(false); }
  void TearDown() override {
    sampler_.Stop();
    diagnostics::End(true);
  }
  void Select(std::string local, std::string remote, std::string protocol) {
    sampler_.Rebase();
    sampler_.Selected(peer_.get(), local, remote);
    diagnostics::Observe("ICE_SELECTED local=" + local + " remote=" + remote +
                         " transport=" + protocol);
  }
  void CaptureOneRequest() {
    EXPECT_CALL(*peer_, GetStats(testing::_))
        .WillOnce(
            [this](webrtc::RTCStatsCollectorCallback* cb) { pending_ = cb; });
  }

  base::test::SingleThreadTaskEnvironment env_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  webrtc::scoped_refptr<webrtc::MockPeerConnectionInterface> peer_ =
      webrtc::MockPeerConnectionInterface::Create();
  webrtc::scoped_refptr<webrtc::RTCStatsCollectorCallback> pending_;
  VideoStatsSampler sampler_;
};

TEST_F(RouteTransitionTest, OneLookupResolvesPeerReflexiveOnSameGeneration) {
  CaptureOneRequest();
  Select("host", "prflx", "udp");
  env_.FastForwardBy(base::Milliseconds(300));
  EXPECT_FALSE(pending_);
  env_.FastForwardBy(base::Milliseconds(1200));
  ASSERT_TRUE(pending_);
  pending_->OnStatsDelivered(Report(1, "relay"));
  env_.FastForwardBy(base::Seconds(5));
  const auto view = diagnostics::Read();
  EXPECT_EQ(view.fields.at("ice_generation"), "1");
  EXPECT_EQ(view.fields.at("ice_remote"), "prflx");
  EXPECT_EQ(view.fields.at("route"), "relay");
  EXPECT_EQ(view.fields.at("transport"), "udp");
}

TEST_F(RouteTransitionTest, UnresolvedCandidateDoesNotStartPolling) {
  CaptureOneRequest();
  Select("host", "prflx", "udp");
  env_.FastForwardBy(base::Milliseconds(1500));
  ASSERT_TRUE(pending_);
  pending_->OnStatsDelivered(Report(1, "prflx"));
  env_.FastForwardBy(base::Minutes(1));
  const auto view = diagnostics::Read();
  EXPECT_EQ(view.fields.at("ice_remote"), "prflx");
  EXPECT_FALSE(view.fields.contains("ice_resolved_remote"));
}

TEST_F(RouteTransitionTest, VideoCounterResetIsNotASelection) {
  CaptureOneRequest();
  Select("host", "prflx", "udp");
  env_.FastForwardBy(base::Milliseconds(500));
  sampler_.Rebase();
  env_.FastForwardBy(base::Seconds(1));
  ASSERT_TRUE(pending_);
  pending_->OnStatsDelivered(Report(1, "relay"));
  env_.RunUntilIdle();
  const auto view = diagnostics::Read();
  EXPECT_EQ(view.fields.at("ice_generation"), "1");
  EXPECT_EQ(view.fields.at("ice_resolved_remote"), "relay");
}

TEST_F(RouteTransitionTest, OldStatsCannotCorrectTheNextPair) {
  CaptureOneRequest();
  Select("host", "prflx", "udp");
  env_.FastForwardBy(base::Seconds(2));
  ASSERT_TRUE(pending_);
  pending_->OnStatsDelivered(Report(1, "relay"));
  Select("host", "host", "udp");
  env_.FastForwardBy(base::Seconds(2));
  const auto view = diagnostics::Read();
  EXPECT_EQ(view.fields.at("ice_generation"), "2");
  EXPECT_FALSE(view.fields.contains("ice_resolved_remote"));
  EXPECT_EQ(view.fields.at("route"), "direct");
}

TEST_F(RouteTransitionTest, SwitchOrStopCancelsTheDelayedLookup) {
  EXPECT_CALL(*peer_, GetStats(testing::_)).Times(0);
  Select("host", "prflx", "udp");
  env_.FastForwardBy(base::Milliseconds(500));
  Select("host", "relay", "udp");
  env_.FastForwardBy(base::Seconds(2));
  Select("host", "prflx", "udp");
  sampler_.Stop();
  env_.FastForwardBy(base::Seconds(2));
}

TEST_F(RouteTransitionTest, DualRelayThenViewerOnlyThenDirect) {
  EXPECT_CALL(*peer_, GetStats(testing::_)).Times(0);
  for (int user : {0, 2000000, 5000000}) {
    SCOPED_TRACE(user);
    const int limit = ViewerReceiveLimit(true, true, 3200, user);
    Select("relay", "relay", "tcp");
    EXPECT_EQ(VideoSendRates(true, "tcp", 3200, 0, limit).maximum, limit);
    // The intermediate Host pair is UDP, with the Viewer still on TURN/TCP.
    env_.FastForwardBy(base::Milliseconds(200));
    Select("host", "relay", "udp");
    EXPECT_EQ(VideoSendRates(true, "udp", 3200, 0, limit).maximum, limit);
    env_.FastForwardBy(base::Milliseconds(560));
    Select("host", "host", "udp");
    // A Host sample can arrive before the Viewer's direct update.
    EXPECT_EQ(VideoSendRates(false, "udp", 3200, 0, limit).maximum, limit);
    env_.FastForwardBy(base::Milliseconds(275));
    const int direct = ViewerReceiveLimit(false, false, 3200, user);
    EXPECT_EQ(
        VideoSendRates(false, "udp", 3200, kLegacyVideoMinBps, direct).maximum,
        user ? user : kMaxVideoBps);
  }
  const auto final_view = diagnostics::Read();
  EXPECT_EQ(final_view.fields.at("ice_generation"), "9");
}

TEST_F(RouteTransitionTest, FourSelectionsWithOnlyThreeVideoEpochs) {
  // TURN on both ends, then Host only, then Viewer only, then direct.
  // The Host-only pair lives for 565 ms between two periodic reports.
  diagnostics::Begin(true);
  std::vector<uint64_t> epochs;
  auto deliver = [](uint32_t generation, const char* local,
                    const char* remote) {
    return [=](webrtc::RTCStatsCollectorCallback* cb) {
      EXPECT_EQ(diagnostics::Read().fields.at("ice_generation"),
                std::to_string(generation));
      auto report = Report(generation, remote, false, false, local);
      auto video = std::make_unique<webrtc::RTCOutboundRtpStreamStats>(
          "video", report->timestamp());
      video->transport_id = "bundle";
      video->kind = "video";
      video->bytes_sent = 500;
      video->retransmitted_bytes_sent = 0;
      video->nack_count = 0;
      video->pli_count = 0;
      report->AddStats(std::move(video));
      cb->OnStatsDelivered(report);
    };
  };
  EXPECT_CALL(*peer_, GetStats(testing::_))
      .WillOnce(deliver(1, "relay", "relay"))
      .WillOnce(deliver(3, "host", "relay"))
      .WillOnce(deliver(4, "host", "host"));
  sampler_.Start(peer_.get(),
                 base::BindLambdaForTesting(
                     [&](const VideoReading& reading,
                         const std::optional<VideoInterval>& interval) {
                       EXPECT_FALSE(interval);
                       epochs.push_back(reading.route);
                     }));
  Select("relay", "relay", "tcp");
  env_.FastForwardBy(base::Milliseconds(1100));
  Select("relay", "host", "tcp");
  env_.FastForwardBy(base::Milliseconds(565));
  Select("host", "relay", "udp");
  env_.FastForwardBy(base::Milliseconds(435));
  Select("host", "host", "udp");
  env_.FastForwardBy(base::Milliseconds(900));
  sampler_.Stop();
  EXPECT_THAT(epochs, testing::ElementsAre(1, 2, 3));
  EXPECT_EQ(diagnostics::Read().fields.at("ice_generation"), "4");
}

TEST_F(RouteTransitionTest, ViewerDirectFirstStillHonorsHostRelay) {
  EXPECT_CALL(*peer_, GetStats(testing::_)).Times(0);
  Select("relay", "relay", "tcp");
  const int limit = ViewerReceiveLimit(true, true, 3200, 0);
  EXPECT_EQ(VideoSendRates(true, "tcp", 3200, 0, limit).maximum, 3200000);
  Select("relay", "host", "tcp");
  const int direct = ViewerReceiveLimit(false, false, 3200, 0);
  EXPECT_EQ(
      VideoSendRates(true, "tcp", 3200, kLegacyVideoMinBps, direct).maximum,
      3200000);
  env_.FastForwardBy(base::Milliseconds(560));
  Select("host", "host", "udp");
  EXPECT_EQ(
      VideoSendRates(false, "udp", 3200, kLegacyVideoMinBps, direct).maximum,
      kMaxVideoBps);
  EXPECT_EQ(diagnostics::Read().fields.at("ice_generation"), "3");
}

}  // namespace
}  // namespace remote_desktop

int main(int argc, char** argv) {
  testing::InitGoogleMock(&argc, argv);
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  TestTimeouts::Initialize();
  return RUN_ALL_TESTS();
}
