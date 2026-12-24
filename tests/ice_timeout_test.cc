#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/task_environment.h"
#include "remote_desktop/shared/ice_fallback.h"
#include "remote_desktop/shared/ice_timing.h"
#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/field_trials_view.h"
#include "third_party/webrtc/api/test/mock_packet_socket_factory.h"
#include "third_party/webrtc/p2p/base/connection.h"
#include "third_party/webrtc/p2p/base/port.h"
#include "third_party/webrtc/rtc_base/time_utils.h"

namespace remote_desktop {
namespace {
using namespace webrtc;

// Advance WebRTC's ICE clock and its queued STUN tasks together. No sockets,
// network threads or wall-clock sleeps are needed.
class IceQueue final : public TaskQueueBase, public ClockInterface {
 public:
  IceQueue() : current_(this), previous_(SetClockForTesting(this)) {}
  ~IceQueue() override { SetClockForTesting(previous_); }

  int64_t TimeNanos() const override {
    return base::TimeTicks::Now().since_origin().InNanoseconds();
  }
  void Delete() override { ADD_FAILURE() << "The fixture owns the queue"; }

 private:
  using Task = absl::AnyInvocable<void() &&>;
  void Post(Task task, base::TimeDelta delay) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce([](Task work) { std::move(work)(); }, std::move(task)),
        delay);
  }
  void PostTaskImpl(Task task,
                    const PostTaskTraits&,
                    const Location&) override {
    Post(std::move(task), base::TimeDelta());
  }
  void PostDelayedTaskImpl(Task task,
                           TimeDelta delay,
                           const PostDelayedTaskTraits&,
                           const Location&) override {
    Post(std::move(task), base::Microseconds(delay.us()));
  }
  CurrentTaskQueueSetter current_;
  ClockInterface* previous_;
};

// Use host and TURN ports on the same network. Use the real connection
// lifetime, ping bookkeeping and controller. Only packet delivery is simulated.
class MemoryPort final : public Port {
 public:
  MemoryPort(PortParametersRef args,
             BasicIceController& controller,
             ProtocolType protocol = PROTO_UDP)
      : Port(std::move(args),
             protocol == PROTO_UDP ? IceCandidateType::kHost
                                   : IceCandidateType::kRelay,
             0,
             0),
        controller_(controller),
        protocol_(protocol) {
    SetIceRole(ICEROLE_CONTROLLING);
    PrepareAddress();
  }
  void PrepareAddress() override {
    if (protocol_ != PROTO_UDP) {
      SocketAddress relay("192.0.2.4", 5003);
      AddAddress(relay, relay, {}, "udp", ProtoToString(protocol_), "",
                 IceCandidateType::kRelay, ICE_TYPE_PREFERENCE_RELAY_TCP, 0, "",
                 true);
      return;
    }
    SocketAddress address("192.0.2.1", 5000);
    AddAddress(address, address, {}, "udp", "", "", IceCandidateType::kHost,
               ICE_TYPE_PREFERENCE_HOST, 0, "", true);
  }
  bool SupportsProtocol(absl::string_view p) const override {
    return p == "udp";
  }
  ProtocolType GetProtocol() const override { return protocol_; }

  Connection* CreateConnection(const Candidate& remote,
                               CandidateOrigin) override {
    auto* conn = new ProxyConnection(env(), NewWeakPtr(), 0, remote);
    AddOrReplaceConnection(conn);
    controller_.AddConnection(conn);
    return conn;
  }
  void DestroyConnectionAsync(Connection* conn) override {
    controller_.OnConnectionDestroyed(conn);
    Port::DestroyConnectionAsync(conn);
  }
  int SendTo(std::span<const uint8_t> data,
             const SocketAddress&,
             const AsyncSocketPacketOptions&,
             bool) override {
    return static_cast<int>(data.size());
  }
  int SetOption(Socket::Option, int) override { return -1; }
  int GetOption(Socket::Option, int*) override { return -1; }
  int GetError() override { return 0; }
  void OnSentPacket(AsyncPacketSocket*, const SentPacketInfo&) override {}

 private:
  BasicIceController& controller_;
  const ProtocolType protocol_;
};

IceConfig DesktopConfig() {
  PeerConnectionInterface::RTCConfiguration config;
  ConfigureDesktopIce(config);
  return IceConfig(config);
}

class IceTimeoutTest : public testing::Test {
 protected:
  void SetUp() override {
    controller_.SetIceConfig(config_);
    Add(true);
    Add(false);
    RefreshRelay();
    controller_.SetSelectedConnection(Relay());
  }

  Connection* Direct() { return port_.GetConnection(direct_); }
  Connection* Relay() { return port_.GetConnection(relay_); }

  void Add(bool relay) {
    Candidate candidate;
    candidate.set_component(1);
    candidate.set_protocol("udp");
    candidate.set_username("peer");
    candidate.set_password("test-remote-ice-password");
    candidate.set_address(relay ? relay_ : direct_);
    candidate.set_type(relay ? IceCandidateType::kRelay
                             : IceCandidateType::kHost);
    candidate.set_priority(
        (relay ? ICE_TYPE_PREFERENCE_RELAY_UDP : ICE_TYPE_PREFERENCE_HOST)
        << 24);
    auto* conn =
        port_.CreateConnection(candidate, PortInterface::ORIGIN_MESSAGE);
    Configure(conn);
  }
  void Configure(Connection* conn) {
    conn->set_unwritable_min_checks(config_.ice_unwritable_min_checks);
    conn->SetReceivingTimeout(config_.receiving_timeout);
    conn->SetUnwritableTimeout(config_.ice_unwritable_timeout);
    conn->SetInactiveTimeout(config_.ice_inactive_timeout);
  }
  static auto Now() { return Timestamp::Millis(TimeMillis()); }
  void Ping(Connection* conn) {
    conn->Ping(Now());
    controller_.MarkConnectionPinged(conn);
  }
  static void Reply(Connection* conn) {
    conn->ReceivedPingResponse(TimeDelta::Millis(10), "");
  }
  void RefreshRelay() {
    Ping(Relay());
    Reply(Relay());
  }
  void Advance(int ms) {
    time_.FastForwardBy(base::Milliseconds(ms));
    if (Direct()) {
      Direct()->UpdateState(Now());
    }
    time_.RunUntilIdle();
  }
  // The relay always answers. As soon as a direct check gets a response,
  // stop so the caller can inspect the controller's next switching decision.
  void RunChecks(int remaining_ms, bool direct_reachable) {
    auto last_ping = Now();
    while (remaining_ms > 0) {
      Relay()->UpdateState(Now());
      const auto poll = controller_.GetConnectionToPing(last_ping);
      if (poll.connection) {
        if (*poll.connection == Relay()) {
          RefreshRelay();
          ++relay_checks_;
        } else {
          ASSERT_NE(Direct(), nullptr);
          ASSERT_EQ(*poll.connection, Direct());
          Ping(Direct());
          ++direct_checks_;
          if (direct_reachable) {
            Reply(Direct());
            return;
          }
        }
        last_ping = Now();
      }
      ASSERT_GT(poll.recheck_delay_ms, 0);
      const int step = std::min(remaining_ms, poll.recheck_delay_ms);
      Advance(step);
      remaining_ms -= step;
    }
    ASSERT_FALSE(Relay()->weak());
  }
  void ExpectDirectRecovery() {
    ASSERT_NE(Direct(), nullptr);
    const int previous = direct_checks_;
    RunChecks(2000, true);
    ASSERT_NE(Direct(), nullptr);
    EXPECT_GT(direct_checks_, previous);
    EXPECT_TRUE(Direct()->writable());
    EXPECT_EQ(
        controller_
            .SortAndSwitchConnection(IceSwitchReason::CONNECT_STATE_CHANGE)
            .connection,
        Direct());
  }

  int relay_checks_ = 0;
  int direct_checks_ = 0;
  base::test::SingleThreadTaskEnvironment time_{
      base::test::TaskEnvironment::TimeSource::MOCK_TIME};
  IceQueue queue_;
  const Environment env_ = WithStreamRelayGathering(CreateEnvironment());
  const IceConfig config_ = DesktopConfig();
  const IceFieldTrials trials_;
  DesktopIceController controller_{IceControllerFactoryArgs{
      .env = env_,
      .ice_transport_state_func =
          [] { return IceTransportStateInternal::STATE_COMPLETED; },
      .ice_role_func = [] { return ICEROLE_CONTROLLING; },
      .is_connection_pruned_func =
          [](const Connection* c) { return c->pruned(); },
      .ice_field_trials = &trials_,
  }};
  testing::StrictMock<MockPacketSocketFactory> sockets_;
  Network network_{"test", "test", SocketAddress("192.0.2.0", 0).ipaddr(), 24};
  const SocketAddress direct_{"192.0.2.2", 5001};
  const SocketAddress relay_{"192.0.2.3", 5002};
  MemoryPort port_{{.env = env_,
                    .network_thread = &queue_,
                    .socket_factory = &sockets_,
                    .network = &network_,
                    .ice_username_fragment = "test",
                    .ice_password = "test-local-ice-password"},
                   controller_};
};

TEST_F(IceTimeoutTest, StreamRelayTakesOverAfterDirectUdpLoss) {
  EXPECT_THAT(env_.field_trials().Lookup("WebRTC-IceFieldTrials"),
              testing::HasSubstr("stop_gather_on_strongly_connected:false"));
  Ping(Direct());
  Reply(Direct());
  controller_.SetSelectedConnection(Direct());

  // The stream TURN allocation finishes after direct ICE succeeds. SDP
  // carries the relay address, UDP protocol and priority, not the first hop.
  MemoryPort turn({.env = env_,
                   .network_thread = &queue_,
                   .socket_factory = &sockets_,
                   .network = &network_,
                   .ice_username_fragment = "test",
                   .ice_password = "test-local-ice-password"},
                  controller_, PROTO_TCP);
  Candidate remote = Relay()->remote_candidate();
  const SocketAddress address("192.0.2.5", 5004);
  remote.set_address(address);
  remote.set_priority(ICE_TYPE_PREFERENCE_RELAY_TCP << 24);
  Configure(turn.CreateConnection(remote, PortInterface::ORIGIN_MESSAGE));
  auto* mixed = turn.CreateConnection(Relay()->remote_candidate(),
                                      PortInterface::ORIGIN_MESSAGE);
  Configure(mixed);
  controller_.SortAndSwitchConnection(IceSwitchReason::CONNECT_STATE_CHANGE);
  const auto pruned = controller_.PruneConnections();
  EXPECT_THAT(pruned, testing::Contains(mixed));
  EXPECT_THAT(pruned, testing::Contains(Relay()));
  for (auto* c : {Relay(), mixed, turn.GetConnection(address)}) {
    if (std::ranges::find(pruned, c) != pruned.end()) {
      c->Prune();
    }
  }

  // Keep direct healthy beyond the lifetime of an unanswered, pruned pair.
  // Only an unpruned pair can get its first response on the healthy path.
  for (int i = 0; i < 16; ++i) {
    Ping(Direct());
    Reply(Direct());
    auto* backup = turn.GetConnection(address);
    if (backup && backup->active()) {
      Ping(backup);
      Reply(backup);
    }
    Advance(700);
    if (auto* current = turn.GetConnection(address)) {
      current->UpdateState(Now());
    }
    time_.RunUntilIdle();
  }
  auto* backup = turn.GetConnection(address);
  ASSERT_NE(backup, nullptr);
  ASSERT_TRUE(backup->writable());
  EXPECT_FALSE(
      controller_.SortAndSwitchConnection(IceSwitchReason::CONNECT_STATE_CHANGE)
          .connection);

  // Both UDP first hops now lose every packet. Only the stream pair replies.
  for (int i = 0; i < 4; ++i) {
    Ping(Direct());
    Ping(backup);
    Reply(backup);
    Advance(700);
    backup->UpdateState(Now());
  }
  ASSERT_NE(Direct(), nullptr);
  EXPECT_FALSE(Direct()->writable());
  EXPECT_EQ(
      controller_.SortAndSwitchConnection(IceSwitchReason::CONNECT_STATE_CHANGE)
          .connection,
      backup);
}

TEST_F(IceTimeoutTest, NeverAnsweredPairCanRecoverAtTwelveSeconds) {
  Ping(Direct());
  RunChecks(12000, false);
  EXPECT_GT(direct_checks_, 0);
  ExpectDirectRecovery();
}

TEST_F(IceTimeoutTest, DeadlineIsFromFirstUnansweredCheck) {
  Ping(Direct());
  Advance(12000);
  ASSERT_NE(Direct(), nullptr);
  Ping(Direct());
  Advance(3000);
  ASSERT_NE(Direct(), nullptr);
  EXPECT_TRUE(Direct()->active());
  Advance(1);
  EXPECT_EQ(Direct(), nullptr);
  EXPECT_THAT(controller_.GetConnections(), testing::ElementsAre(Relay()));
}

TEST_F(IceTimeoutTest, NoAutomaticReprobeAfterRemovalButNewPairWorks) {
  Ping(Direct());
  EXPECT_FALSE(config_.gather_continually());
  RunChecks(20000, false);
  ASSERT_EQ(Direct(), nullptr);
  ASSERT_GT(direct_checks_, 0);
  const int previous_direct = direct_checks_;
  const int previous_relay = relay_checks_;
  RunChecks(14000, true);
  EXPECT_EQ(direct_checks_, previous_direct);
  EXPECT_GT(relay_checks_, previous_relay);
  ASSERT_EQ(Direct(), nullptr);
  // A newly supplied pair is a positive control, not automatic ICE restart.
  Add(false);
  ExpectDirectRecovery();
}

TEST_F(IceTimeoutTest, LongerLifetimeControlKeepsTheSamePairAtTwentySeconds) {
  Direct()->SetInactiveTimeout(TimeDelta::Seconds(25));
  Ping(Direct());
  RunChecks(20000, false);
  EXPECT_GT(direct_checks_, 0);
  ExpectDirectRecovery();
}

TEST_F(IceTimeoutTest,
       PreviouslyAnsweredPairIsRetainedAndRecheckedOnWeakRelay) {
  Ping(Direct());
  Reply(Direct());
  Advance(100);
  Ping(Direct());
  Advance(1000);
  Ping(Direct());
  Advance(1000);
  Ping(Direct());
  Advance(18000);
  ASSERT_NE(Direct(), nullptr);
  EXPECT_FALSE(Direct()->active());
  RefreshRelay();
  EXPECT_EQ(controller_.FindNextPingableConnection(), nullptr);
  Ping(Relay());
  Advance(2000);
  Relay()->UpdateState(Now());
  ASSERT_TRUE(Relay()->weak());
  ASSERT_NE(Direct(), nullptr);
  // The selected relay still has priority when its own check is overdue.
  ASSERT_EQ(controller_.FindNextPingableConnection(), Relay());
  Ping(Relay());
  Advance(50);
  ASSERT_EQ(controller_.FindNextPingableConnection(), Direct());
  Ping(Direct());
  Reply(Direct());
  EXPECT_TRUE(Direct()->writable());
}

}  // namespace
}  // namespace remote_desktop
