// Model the SCTP callbacks that can run before the pipe owner calls Start().
#include <memory>
#include <string>
#include <vector>

#include "base/at_exit.h"
#include "base/memory/raw_ptr.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "remote_desktop/shared/upload.pb.h"
#include "remoting/base/compound_buffer.h"
#include "remoting/protocol/webrtc_data_stream_adapter.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/make_ref_counted.h"

namespace {
using remote_desktop::ChatPacket;
using remoting::protocol::WebrtcDataStreamAdapter;
using Channel = webrtc::DataChannelInterface;

class FakeChannel : public Channel {
 public:
  explicit FakeChannel(DataState state) : state_(state) {}

  void RegisterObserver(webrtc::DataChannelObserver* observer) override {
    observer_ = observer;
    if (state_ == kOpen) {
      // Queued packets are replayed, but kOpen itself is not.
      ChatPacket packet;
      packet.set_id(1);
      packet.set_text("首条消息");
      observer_->OnMessage(webrtc::DataBuffer(packet.SerializeAsString()));
    }
  }
  void UnregisterObserver() override { observer_ = nullptr; }
  void Notify(DataState state) {
    state_ = state;
    observer_->OnStateChange();
  }
  DataState state() const override { return state_; }
  std::string label() const override { return "wrd-chat-v1"; }
  bool reliable() const override { return true; }
  int id() const override { return 1; }
  uint32_t messages_sent() const override { return 0; }
  uint64_t bytes_sent() const override { return 0; }
  uint32_t messages_received() const override { return 0; }
  uint64_t bytes_received() const override { return 0; }
  uint64_t buffered_amount() const override { return 0; }
  void Close() override { state_ = kClosed; }

 private:
  DataState state_;
  raw_ptr<webrtc::DataChannelObserver> observer_ = nullptr;
};

class Events final : public remoting::protocol::MessagePipe::EventHandler {
 public:
  void OnMessagePipeOpen() override { events.emplace_back("open"); }
  void OnMessagePipeClosed() override { events.emplace_back("close"); }
  void OnMessageReceived(
      std::unique_ptr<remoting::CompoundBuffer> buffer) override {
    ChatPacket packet;
    remoting::CompoundBufferInputStream stream(buffer.get());
    EXPECT_TRUE(packet.ParseFromZeroCopyStream(&stream));
    EXPECT_EQ(packet.id(), 1u);
    events.push_back(packet.text());
  }
  std::vector<std::string> events;
};

void CheckOpen(Channel::DataState initial) {
  auto channel = webrtc::make_ref_counted<FakeChannel>(initial);
  Events handler;
  WebrtcDataStreamAdapter pipe(channel);
  pipe.Start(&handler);
  if (initial == Channel::kConnecting) {
    channel->Notify(Channel::kOpen);
  }
  EXPECT_TRUE(handler.events.empty());
  base::RunLoop().RunUntilIdle();
  std::vector<std::string> expected{"open"};
  if (initial == Channel::kOpen) {
    expected.emplace_back("首条消息");
  }
  EXPECT_TRUE(handler.events == expected);

  channel->Notify(Channel::kOpen);
  channel->Notify(Channel::kClosing);
  channel->Notify(Channel::kClosed);
  base::RunLoop().RunUntilIdle();
  expected.emplace_back("close");
  EXPECT_TRUE(handler.events == expected);
}

void CheckClosedBeforeStart(Channel::DataState initial) {
  auto channel = webrtc::make_ref_counted<FakeChannel>(initial);
  Events handler;
  WebrtcDataStreamAdapter pipe(channel);
  if (initial == Channel::kOpen) {
    channel->Notify(Channel::kClosing);
  }
  base::RunLoop().RunUntilIdle();
  pipe.Start(&handler);
  EXPECT_TRUE(handler.events.empty());
  channel->Notify(Channel::kClosed);
  base::RunLoop().RunUntilIdle();
  EXPECT_TRUE(handler.events == std::vector<std::string>{"close"});
}
}  // namespace

TEST(DataChannelTest, Open) {
  base::AtExitManager exit;
  base::SingleThreadTaskExecutor tasks;
  CheckOpen(Channel::kConnecting);
  CheckOpen(Channel::kOpen);
  base::RunLoop().RunUntilIdle();
}

TEST(DataChannelTest, CloseBeforeStart) {
  base::AtExitManager exit;
  base::SingleThreadTaskExecutor tasks;
  CheckClosedBeforeStart(Channel::kOpen);
  CheckClosedBeforeStart(Channel::kClosing);
  CheckClosedBeforeStart(Channel::kClosed);
  base::RunLoop().RunUntilIdle();
}
