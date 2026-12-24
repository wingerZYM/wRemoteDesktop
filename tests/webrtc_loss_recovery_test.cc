#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "remote_desktop/shared/desktop_field_trials.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/field_trials_view.h"
#include "third_party/webrtc/api/transport/network_types.h"
#include "third_party/webrtc/api/units/data_rate.h"
#include "third_party/webrtc/api/units/data_size.h"
#include "third_party/webrtc/api/units/time_delta.h"
#include "third_party/webrtc/api/units/timestamp.h"
#include "third_party/webrtc/modules/congestion_controller/goog_cc/goog_cc_network_control.h"
#include "third_party/webrtc/modules/congestion_controller/goog_cc/loss_based_bwe_v2.h"
#include "third_party/webrtc/system_wrappers/include/clock.h"

namespace {

using webrtc::DataRate;
using webrtc::LossBasedBweV2;
using webrtc::LossBasedState;
using webrtc::TimeDelta;
using webrtc::Timestamp;

constexpr int kLowAckKbps = 1252;
constexpr int kObservationsPerSecond = 4;
constexpr int kRecoveryObservations = 92 * kObservationsPerSecond;
constexpr auto kDelayEstimate = DataRate::KilobitsPerSec(3000);

// Only packet timestamps drive the loss estimator's clock. Acknowledged
// throughput is a separate GCC input, varied independently of this trace.
class Trace {
 public:
  explicit Trace(const webrtc::FieldTrialsView* trials) : bwe_(trials) {
    bwe_.SetMinMaxBitrate(DataRate::KilobitsPerSec(100),
                          DataRate::KilobitsPerSec(5500));
  }

  void Start(int lost_per_batch) {
    for (int i = 0; i < 2 * kObservationsPerSecond; ++i) {
      Step(2500, 0, false);
    }
    ASSERT_TRUE(bwe_.IsReady());
    ASSERT_EQ(result().bandwidth_estimate, kDelayEstimate);
    for (int i = 0; i < kObservationsPerSecond; ++i) {
      Step(1950, lost_per_batch, false);
    }
  }

  void Step(int ack_kbps, int lost = 0, bool in_alr = true) {
    std::array<webrtc::PacketResult, 100> feedback;
    for (auto& packet : feedback) {
      clock_.AdvanceTimeMicroseconds(2500);
      auto& sent = packet.sent_packet;
      sent.sequence_number = sequence_++;
      sent.send_time = clock_.CurrentTime() - TimeDelta::Millis(20);
      sent.size = webrtc::DataSize::Bytes(in_alr ? 391 : 781);
      if (lost > 0) {
        packet.receive_time = Timestamp::PlusInfinity();
        --lost;
      } else {
        packet.receive_time = clock_.CurrentTime();
      }
    }
    bwe_.SetAcknowledgedBitrate(DataRate::KilobitsPerSec(ack_kbps));
    bwe_.UpdateBandwidthEstimate(feedback, kDelayEstimate, in_alr);
  }

  LossBasedBweV2::Result result() const { return bwe_.GetLossBasedResult(); }

 private:
  webrtc::SimulatedClock clock_{Timestamp::Seconds(100)};
  LossBasedBweV2 bwe_;
  int64_t sequence_ = 0;
};

TEST(LossRecovery, LowAcknowledgedRateWithoutLossKeepsDelayEstimate) {
  Trace trace(nullptr);
  ASSERT_NO_FATAL_FAILURE(trace.Start(0));
  for (int i = 0; i < kRecoveryObservations; ++i) {
    trace.Step(kLowAckKbps);
  }
  EXPECT_EQ(trace.result().state, LossBasedState::kDelayBasedEstimate);
  EXPECT_EQ(trace.result().bandwidth_estimate, kDelayEstimate);
}

void CheckRecovery(const webrtc::FieldTrialsView* trials, bool expect_padding) {
  // Repeat the identical loss episode and 92 s of clean feedback. Only
  // change the acknowledged rate for the final 68 s (past the 60 s hold).
  for (int ack : {kLowAckKbps, 1800, 2600}) {
    SCOPED_TRACE(ack);
    Trace trace(trials);
    ASSERT_NO_FATAL_FAILURE(trace.Start(22));
    ASSERT_EQ(trace.result().state, LossBasedState::kDecreasing);
    const auto after_loss = trace.result().bandwidth_estimate;
    ASSERT_GT(after_loss, DataRate::KilobitsPerSec(kLowAckKbps) * 1.5);
    ASSERT_LT(after_loss, DataRate::KilobitsPerSec(2100));

    bool padding = false;
    bool increasing = false;
    auto peak = after_loss;
    for (int i = 0; i < kRecoveryObservations; ++i) {
      trace.Step(kLowAckKbps);
      const auto result = trace.result();
      padding |= result.state == LossBasedState::kIncreaseUsingPadding;
      increasing |= result.state == LossBasedState::kIncreasing;
      peak = std::max(peak, result.bandwidth_estimate);
    }
    EXPECT_EQ(padding, expect_padding);
    EXPECT_EQ(increasing, !expect_padding);
    // Transitions out of kDecreasing may add a few bits per second.
    EXPECT_LE(peak, after_loss + DataRate::KilobitsPerSec(1));
    EXPECT_GE(trace.result().bandwidth_estimate, after_loss);
    if (ack == kLowAckKbps) {
      testing::Test::RecordProperty("after_loss_bps", after_loss.bps());
      testing::Test::RecordProperty("after_92s_bps",
                                    trace.result().bandwidth_estimate.bps());
    }

    for (int i = 0; i < 68 * kObservationsPerSecond; ++i) {
      trace.Step(ack);
    }
    const auto final = trace.result();
    testing::Test::RecordProperty("ack_" + std::to_string(ack) + "_final_bps",
                                  final.bandwidth_estimate.bps());
    if (ack == kLowAckKbps) {
      EXPECT_GE(final.bandwidth_estimate, after_loss);
      EXPECT_LE(final.bandwidth_estimate,
                after_loss + DataRate::KilobitsPerSec(1));
    } else if (ack == 1800) {
      // This acknowledged rate is below 1.3 times the last hold rate.
      EXPECT_NEAR(final.bandwidth_estimate.bps(), 1800000 * 1.2, 1000);
    } else {
      EXPECT_EQ(final.bandwidth_estimate, kDelayEstimate);
      EXPECT_EQ(final.state, LossBasedState::kDelayBasedEstimate);
    }
  }
}

TEST(LossRecovery, UpstreamRampUpAfterLoss) {
  CheckRecovery(nullptr, /*expect_padding=*/true);
}

TEST(LossRecovery, DesktopHostLimitsRampUpWithoutRecoveryPadding) {
  const auto env = webrtc::CreateEnvironment();
  const remote_desktop::DesktopFieldTrials trials(env, nullptr);
  CheckRecovery(&trials, /*expect_padding=*/false);
}

// Exercise the controller around LossBasedBweV2. Transport feedback is
// always present. A receiver report is a separate RTCP aggregate input.
DataRate PeakPadding(const webrtc::FieldTrialsView* trials,
                     bool receiver_report,
                     bool burst_loss) {
  webrtc::SimulatedClock clock(Timestamp::Seconds(100));
  auto env = trials ? webrtc::CreateEnvironment(&clock, trials)
                    : webrtc::CreateEnvironment(&clock);
  webrtc::NetworkControllerConfig config(env);
  config.constraints.at_time = clock.CurrentTime();
  config.constraints.starting_rate = kDelayEstimate;
  config.constraints.min_data_rate = DataRate::KilobitsPerSec(100);
  config.constraints.max_data_rate = DataRate::KilobitsPerSec(5500);
  config.stream_based_config.requests_alr_probing = true;
  config.stream_based_config.max_padding_rate = DataRate::KilobitsPerSec(80);
  webrtc::GoogCcNetworkController controller(config, {});
  controller.OnNetworkAvailability(
      {.at_time = clock.CurrentTime(), .network_available = true});
  webrtc::ProcessInterval tick;
  tick.at_time = clock.CurrentTime();
  controller.OnProcessInterval(tick);

  // 100 ms batches, 2 s warm-up, 1 s with optional loss, 21 s clean.
  // Hold feedback for one extra batch so every receive time is in the past.
  webrtc::TransportPacketsFeedback previous;
  auto peak = DataRate::Zero();
  for (int batch = 0; batch < 240; ++batch) {
    webrtc::TransportPacketsFeedback current;
    for (int i = 0; i < 40; ++i) {
      clock.AdvanceTimeMicroseconds(2500);
      auto& packet = current.packet_feedbacks.emplace_back();
      auto& sent = packet.sent_packet;
      sent.sequence_number = batch * 40 + i;
      sent.size = webrtc::DataSize::Bytes(batch < 30 ? 781 : 391);
      sent.send_time = clock.CurrentTime();
      controller.OnSentPacket(sent);
      const bool lost = burst_loss && batch >= 20 && batch < 30 && i < 9;
      packet.receive_time = lost ? Timestamp::PlusInfinity()
                                 : sent.send_time + TimeDelta::Millis(20);
    }
    if (batch > 0) {
      previous.feedback_time = clock.CurrentTime();
      controller.OnTransportPacketsFeedback(previous);
    }
    previous = current;
    if (receiver_report && batch == 19) {
      webrtc::TransportLossReport report;
      report.receive_time = report.end_time = clock.CurrentTime();
      report.start_time = report.end_time - TimeDelta::Seconds(1);
      report.packets_received_delta = 400;
      controller.OnTransportLossReport(report);
    }
    if (batch > 0) {
      tick.at_time = clock.CurrentTime();
      controller.OnProcessInterval(tick);
    }
    if (batch >= 30) {
      // This is the authorized rate, independent of actual padding bytes.
      auto state = controller.GetNetworkState(clock.CurrentTime());
      peak = std::max(peak, state.pacer_config->pad_rate());
    }
  }
  return peak;
}

void CheckPadding(const webrtc::FieldTrialsView* trials,
                  bool before_report,
                  bool after_report) {
  for (bool report : {false, true}) {
    SCOPED_TRACE(report);
    EXPECT_EQ(PeakPadding(trials, report, false), DataRate::KilobitsPerSec(80));
    const auto recovery = PeakPadding(trials, report, true);
    testing::Test::RecordProperty(report ? "with_rr_bps" : "without_rr_bps",
                                  recovery.bps());
    if (report ? after_report : before_report) {
      EXPECT_GT(recovery, DataRate::KilobitsPerSec(80));
    } else {
      EXPECT_EQ(recovery, DataRate::KilobitsPerSec(80));
    }
  }
}

TEST(LossRecovery, UpstreamCanRequestPaddingBeforeReceiverReport) {
  CheckPadding(nullptr, /*before_report=*/true, /*after_report=*/true);
}

TEST(LossRecovery, DesktopHostKeepsBasePaddingWithOrWithoutReceiverReport) {
  const auto env = webrtc::CreateEnvironment();
  const remote_desktop::DesktopFieldTrials trials(env, nullptr);
  CheckPadding(&trials, /*before_report=*/false, /*after_report=*/false);
}

}  // namespace
