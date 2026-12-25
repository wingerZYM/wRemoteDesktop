#include <memory>
#include <utility>

#include "base/functional/callback.h"
#include "net/base/io_buffer.h"
#include "remote_desktop/viewer/video_stats.h"
#include "remoting/base/compound_buffer.h"
#include "remoting/protocol/frame_stats.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
namespace protocol = remoting::protocol;

// Exercise Chromium's wire decoder, including the asynchronous pipe open.
class Pipe final : public protocol::MessagePipe {
 public:
  explicit Pipe(EventHandler** handler) : handler_(handler) {}
  ~Pipe() override { *handler_ = nullptr; }
  void Start(EventHandler* handler) override { *handler_ = handler; }
  void Send(google::protobuf::MessageLite*, base::OnceClosure) override {
    ADD_FAILURE();
  }

 private:
  EventHandler** handler_;
};

class Sink final : public protocol::VideoStatsStub {
 public:
  void OnVideoFrameStats(uint32_t id,
                         const protocol::HostFrameStats& stats) override {
    ++count;
    timestamp = id;
    input = stats.latest_event_timestamp;
    encode = stats.encode_delay;
  }

  int count = 0;
  uint32_t timestamp = 0;
  base::TimeTicks input;
  base::TimeDelta encode;
  base::WeakPtrFactory<Sink> weak{this};
};

class ViewerVideoStatsTest : public testing::Test {
 protected:
  void Send(uint32_t id, std::optional<int64_t> screen) {
    ASSERT_TRUE(handler);
    remoting::FrameStatsMessage message;
    message.set_frame_id(id);
    if (screen) {
      message.set_screen_id(*screen);
    }
    message.set_encode_time_ms(12);
    message.set_latest_event_timestamp(321987);
    auto data =
        base::MakeRefCounted<net::StringIOBuffer>(message.SerializeAsString());
    auto buffer = std::make_unique<remoting::CompoundBuffer>();
    buffer->Append(data, data->size());
    handler->OnMessageReceived(std::move(buffer));
  }

  protocol::MessagePipe::EventHandler* handler = nullptr;
  remote_desktop::ViewerVideoStats stats;
  Sink sink;
};

TEST_F(ViewerVideoStatsTest, SharedPipeBeforeLayoutAndRenderer) {
  stats.Open("screen_stream", std::make_unique<Pipe>(&handler));
  ASSERT_TRUE(handler);
  handler->OnMessagePipeOpen();
  Send(1, 88);
  stats.Select("screen_stream_88", 88);
  EXPECT_FALSE(stats.is_connected());
  stats.Bind(sink.weak.GetWeakPtr());
  ASSERT_TRUE(stats.is_connected());
  Send(0xf0001234, 17);
  Send(0xf0001234, std::nullopt);
  EXPECT_EQ(sink.count, 0);
  Send(0xf0001234, 88);
  EXPECT_EQ(sink.count, 1);
  EXPECT_EQ(sink.timestamp, 0xf0001234u);
  EXPECT_EQ(sink.input.ToInternalValue(), 321987);
  EXPECT_EQ(sink.encode, base::Milliseconds(12));
}

TEST_F(ViewerVideoStatsTest, SharedPipeAfterLayoutSurvivesSwitchAndRemoval) {
  stats.Select("screen_stream_88", 88);
  stats.Bind(sink.weak.GetWeakPtr());
  stats.Open("screen_stream", std::make_unique<Pipe>(&handler));
  ASSERT_TRUE(handler);
  EXPECT_FALSE(stats.is_connected());
  handler->OnMessagePipeOpen();
  Send(20, 88);
  stats.Select("screen_stream_17", 17);
  Send(21, 17);
  Sink other;
  stats.Bind(other.weak.GetWeakPtr());
  Send(22, 88);
  Send(22, 17);
  EXPECT_EQ(sink.count, 1);
  EXPECT_EQ(other.count, 1);
  other.weak.InvalidateWeakPtrs();
  Send(23, 17);
  EXPECT_EQ(other.count, 1);
  stats.Bind(sink.weak.GetWeakPtr());
  Send(24, 17);
  EXPECT_EQ(sink.timestamp, 24u);
  handler->OnMessagePipeClosed();
  EXPECT_FALSE(handler);
  EXPECT_FALSE(stats.is_connected());
}

TEST_F(ViewerVideoStatsTest, UnrelatedChannelCannotReplaceSharedPipe) {
  stats.Select("screen_stream_17", 17);
  stats.Bind(sink.weak.GetWeakPtr());
  stats.Open("screen_stream", std::make_unique<Pipe>(&handler));
  ASSERT_TRUE(handler);
  handler->OnMessagePipeOpen();
  protocol::MessagePipe::EventHandler* other = nullptr;
  stats.Open("screen_stream_99", std::make_unique<Pipe>(&other));
  EXPECT_FALSE(other);
  Send(5, 17);
  EXPECT_EQ(1, sink.count);
  stats.Select("", std::nullopt);
  Send(6, 17);
  EXPECT_EQ(1, sink.count);
  stats.Close();
  EXPECT_FALSE(handler);
}

TEST_F(ViewerVideoStatsTest,
       ExactStreamAllowsLegacyStatsButNeverAnotherScreen) {
  stats.Select("screen_stream_17", 17);
  stats.Bind(sink.weak.GetWeakPtr());
  stats.Open("screen_stream_17", std::make_unique<Pipe>(&handler));
  ASSERT_TRUE(handler);
  handler->OnMessagePipeOpen();
  Send(42, std::nullopt);
  Send(43, 88);
  EXPECT_EQ(sink.count, 1);
  EXPECT_EQ(sink.timestamp, 42u);
  stats.Select("screen_stream_88", 88);
  stats.Bind(sink.weak.GetWeakPtr());
  EXPECT_FALSE(stats.is_connected());
}
}  // namespace
