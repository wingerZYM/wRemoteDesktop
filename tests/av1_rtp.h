#pragma once
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/api/video/encoded_image.h"
#include "third_party/webrtc/modules/rtp_rtcp/source/rtp_packet_to_send.h"  // nogncheck
#include "third_party/webrtc/modules/rtp_rtcp/source/rtp_packetizer_av1.h"  // nogncheck
#include "third_party/webrtc/modules/rtp_rtcp/source/video_rtp_depacketizer_av1.h"  // nogncheck

namespace remote_desktop::test {
// RTP drops the AV1 temporal delimiter and reconstructs OBU length fields.
// Feed the decoder the same bitstream representation it sees on a call.
inline void RoundTripAv1Payload(webrtc::EncodedImage& image) {
  using Payload = decltype(std::declval<webrtc::RtpPacketToSend>().payload());
  // SAFETY: EncodedImage owns exactly size() bytes at data().
  webrtc::RtpPacketizerAv1 sender(
      UNSAFE_BUFFERS(Payload(image.data(), image.size())), {},
      image.FrameType(), true);
  std::vector<webrtc::RtpPacketToSend> packets;
  while (sender.NumPackets()) {
    ASSERT_TRUE(sender.NextPacket(&packets.emplace_back(nullptr)));
  }
  std::vector<Payload> payloads;
  for (const auto& packet : packets) {
    payloads.push_back(packet.payload());
  }
  webrtc::VideoRtpDepacketizerAv1 receiver;
  auto received = receiver.AssembleFrame(payloads);
  ASSERT_TRUE(received && received->size());
  image.SetEncodedData(received);
}
}  // namespace remote_desktop::test
