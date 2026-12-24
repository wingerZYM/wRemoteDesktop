#pragma once

#include <algorithm>
#include <atomic>
#include <optional>
#include <string_view>

namespace remote_desktop {

// Reserve headroom for audio, data channels, retransmissions and TURN framing
// below the example coturn allocation of 2,000,000 bytes/s.
inline constexpr int kTurnMaxKbps = 12000;
inline constexpr int kTcpVideoMaxBps = 5500000;
inline constexpr int kTcpVideoStartBps = 3000000;
inline constexpr int kLegacyVideoMinBps = 10485760;

constexpr bool IsTcpRelay(bool relayed, std::string_view protocol) {
  return relayed &&
         (protocol == "tcp" || protocol == "tls" || protocol == "ssltcp");
}

// The maximum and zero floor together are the Viewer hint. The remote ICE
// candidate itself does not carry the protocol of its TURN allocation.
constexpr bool TcpDownlink(std::optional<int> minimum,
                           std::optional<int> maximum) {
  // A lower user cap still carries the zero-floor TCP/TLS hint.
  return minimum == 0 && maximum && *maximum > 0 && *maximum <= kTcpVideoMaxBps;
}

struct VideoRates {
  int minimum;
  int maximum;
  int start;
  bool operator==(const VideoRates&) const = default;
};

constexpr int TurnLimitBps(int kbps) {
  return (kbps > 0 ? std::min(kbps, 100000) : kTurnMaxKbps) * 1000;
}

// Advertise the local allocation limit even when only the Viewer sees a
// relay. A direct selection must clear it without losing a user preference.
constexpr int ViewerReceiveLimit(bool relay, bool tcp, int kbps, int user_bps) {
  if (!relay) {
    return user_bps;
  }
  int cap = TurnLimitBps(kbps);
  if (tcp) {
    cap = std::min(cap, kTcpVideoMaxBps);
  }
  return user_bps > 0 ? std::min(cap, user_bps) : cap;
}

// Either endpoint can be the one using a stream-oriented TURN connection.
// The Viewer signals its downlink limit via the existing control channel.
constexpr VideoRates VideoSendRates(bool relayed,
                                    std::string_view protocol,
                                    int turn_kbps,
                                    std::optional<int> minimum,
                                    std::optional<int> maximum) {
  // A TURN allocation can appear as a peer-reflexive UDP candidate on
  // the Host. The legacy Viewer's TCP/TLS hint can only tighten the cap.
  const bool tcp =
      IsTcpRelay(relayed, protocol) || TcpDownlink(minimum, maximum);
  int cap = relayed || tcp ? TurnLimitBps(turn_kbps) : 100000000;
  if (maximum && *maximum > 0) {
    cap = std::min(cap, *maximum);
  }
  if (tcp) {
    cap = std::min(cap, kTcpVideoMaxBps);
    return {0, cap, std::min(cap, kTcpVideoStartBps)};
  }
  const int floor = minimum.value_or(0);
  return {floor > 0 && floor <= cap ? floor : 0, cap, 0};
}

// Each Host session runs in a separate process. Only the transport writes
// this guard; WebRTC still allocates bandwidth among streams. Do not turn a
// connection ceiling into a target for every stream.
inline constexpr int kMaxVideoBps = 100000000;
inline constinit std::atomic<int> host_video_limit_bps{kMaxVideoBps};

inline int BoundedEncoderKbps(int allocation_kbps) {
  return std::min(allocation_kbps,
                  std::max(1, host_video_limit_bps.load() / 1000));
}

// The Chromium 138 and 159 remoting filters disagree about resolution floors.
// Start from the allocation, follow reductions immediately, and close 1/8
// of each remaining increase per input frame. Round up to avoid a dead band.
class EncoderRate {
 public:
  int Update(int allocation_kbps, int intervals = 1) {
    if (allocation_kbps <= 0)
      return 0;
    const int target = std::min(allocation_kbps, kMaxVideoBps / 1000);
    if (current_ == 0 || target <= current_) {
      current_ = target;
    } else {
      // A sparse static update may span several target frame intervals.
      // Cap the catch-up, and never exceed the latest allocation.
      const int steps = std::clamp(intervals, 1, 8);
      for (int i = 0; i < steps; ++i) {
        current_ += (target - current_ + 7) / 8;
      }
    }
    return current_;
  }

 private:
  int current_ = 0;
};

}  // namespace remote_desktop
