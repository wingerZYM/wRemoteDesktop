#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "third_party/webrtc/api/stats/rtc_stats_report.h"
#include "third_party/webrtc/api/stats/rtcstats_objects.h"

namespace remote_desktop {

// A signalled candidate can replace prflx on the same ICE connection.
// Remoting uses max-bundle. Accept only an unambiguous selected pair from
// this selection, never a candidate from the rest of the stats report.
inline std::optional<std::string> ResolvedRemoteCandidate(
    const webrtc::RTCStatsReport& report,
    uint32_t generation,
    std::string_view local_type) {
  const auto transports = report.GetStatsOfType<webrtc::RTCTransportStats>();
  if (transports.size() != 1 || !generation) {
    return std::nullopt;
  }
  const auto& transport = *transports.front();
  if (transport.selected_candidate_pair_changes != generation ||
      !transport.selected_candidate_pair_id) {
    return std::nullopt;
  }
  const auto* pair = report.GetAs<webrtc::RTCIceCandidatePairStats>(
      *transport.selected_candidate_pair_id);
  if (!pair || pair->transport_id != transport.id() ||
      pair->state != "succeeded" || !pair->local_candidate_id ||
      !pair->remote_candidate_id) {
    return std::nullopt;
  }
  const auto* local = report.GetAs<webrtc::RTCLocalIceCandidateStats>(
      *pair->local_candidate_id);
  const auto* remote = report.GetAs<webrtc::RTCRemoteIceCandidateStats>(
      *pair->remote_candidate_id);
  if (!local || !remote || local->transport_id != transport.id() ||
      remote->transport_id != transport.id() ||
      local->candidate_type != local_type) {
    return std::nullopt;
  }
  const auto& type = remote->candidate_type;
  if (type == "relay" || type == "host" || type == "srflx") {
    return type;
  }
  return std::nullopt;
}

}  // namespace remote_desktop
