#pragma once

#include <vector>

#include "third_party/webrtc/api/peer_connection_interface.h"
#include "third_party/webrtc/api/rtp_transceiver_interface.h"

namespace remote_desktop {

// In Unified Plan, StopStandard() retires the sender immediately. M138's
// GetSenders() still lists it until the remote answer completes the stop.
// A new screen needs its limit even before it gets an SSRC. Do not use the
// presence of an SSRC, track or encodings to decide which writes to attempt.
inline std::vector<webrtc::scoped_refptr<webrtc::RtpSenderInterface>>
VideoSendersForUpdate(const webrtc::PeerConnectionInterface& peer) {
  std::vector<webrtc::scoped_refptr<webrtc::RtpSenderInterface>> senders;
  for (const auto& transceiver : peer.GetTransceivers()) {
    // stopping() includes transceivers that have already stopped.
    if (transceiver->media_type() == webrtc::MediaType::VIDEO &&
        !transceiver->stopping()) {
      senders.push_back(transceiver->sender());
    }
  }
  return senders;
}

}  // namespace remote_desktop
