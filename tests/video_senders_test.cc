#include "remote_desktop/shared/video_senders.h"

#include "testing/gmock/include/gmock/gmock.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/test/mock_peerconnectioninterface.h"
#include "third_party/webrtc/api/test/mock_rtp_transceiver.h"
#include "third_party/webrtc/api/test/mock_rtpsender.h"

namespace remote_desktop {
namespace {
using testing::ElementsAre;
using testing::IsEmpty;
using testing::Return;
using webrtc::MediaType;

class VideoSendersTest : public testing::Test {
 protected:
  enum class State { kLive, kStopping, kStopped };

  auto Add(MediaType kind, State state) {
    auto sender = webrtc::MockRtpSender::Create();
    auto tr = webrtc::MockRtpTransceiver::Create();
    EXPECT_CALL(*tr, media_type()).WillRepeatedly(Return(kind));
    EXPECT_CALL(*tr, sender()).WillRepeatedly(Return(sender));
    EXPECT_CALL(*tr, stopping()).WillRepeatedly(Return(state != State::kLive));
    EXPECT_CALL(*tr, stopped())
        .WillRepeatedly(Return(state == State::kStopped));
    EXPECT_CALL(*sender, media_type()).WillRepeatedly(Return(kind));
    // M138 still lists a sender after StopStandard() and before the answer.
    if (state != State::kStopped) {
      senders_.push_back(sender);
    }
    transceivers_.push_back(tr);
    return sender;
  }

  auto Select() {
    auto peer = webrtc::MockPeerConnectionInterface::Create();
    EXPECT_CALL(*peer, GetSenders()).WillRepeatedly(Return(senders_));
    EXPECT_CALL(*peer, GetTransceivers()).WillRepeatedly(Return(transceivers_));
    return VideoSendersForUpdate(*peer);
  }

 private:
  std::vector<webrtc::scoped_refptr<webrtc::RtpSenderInterface>> senders_;
  std::vector<webrtc::scoped_refptr<webrtc::RtpTransceiverInterface>>
      transceivers_;
};

TEST_F(VideoSendersTest, ReplacementBeforeRemoteAnswer) {
  auto previous = Add(MediaType::VIDEO, State::kStopping);
  auto replacement = Add(MediaType::VIDEO, State::kLive);
  // On the failing path the old sender still has an SSRC. The replacement
  // can already receive its limit before it has one.
  EXPECT_CALL(*previous, ssrc()).WillRepeatedly(Return(42u));
  EXPECT_CALL(*replacement, ssrc()).WillRepeatedly(Return(0u));
  EXPECT_THAT(Select(), ElementsAre(replacement));
}

TEST_F(VideoSendersTest, KeepEveryLiveScreenAndExcludeAudio) {
  auto first = Add(MediaType::VIDEO, State::kLive);
  Add(MediaType::AUDIO, State::kLive);
  Add(MediaType::VIDEO, State::kStopped);
  auto second = Add(MediaType::VIDEO, State::kLive);
  EXPECT_THAT(Select(), ElementsAre(first, second));
}

TEST_F(VideoSendersTest, LastScreenStopping) {
  Add(MediaType::VIDEO, State::kStopping);
  EXPECT_THAT(Select(), IsEmpty());
}

TEST_F(VideoSendersTest, MissingLiveEncodingsStillReachTheWriter) {
  auto live = Add(MediaType::VIDEO, State::kLive);
  EXPECT_CALL(*live, GetParameters()).WillOnce(Return(webrtc::RtpParameters()));
  auto selected = Select();
  ASSERT_THAT(selected, ElementsAre(live));
  EXPECT_TRUE(selected.front()->GetParameters().encodings.empty());
}

}  // namespace
}  // namespace remote_desktop
