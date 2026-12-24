#pragma once

#include "third_party/webrtc/api/peer_connection_interface.h"

namespace remote_desktop {

// The default five-second unwritable timeout alone spans the entire Viewer
// frame-rate window. Keep checking the selected pair on quiet desktops and
// leave time for the backup pair to deliver video. A missed check alone
// must not cause a switch. Leave inactivity and ICE restart policy intact.
inline void ConfigureDesktopIce(
    webrtc::PeerConnectionInterface::RTCConfiguration& config) {
  config.stable_writable_connection_ping_interval_ms = 700;
  config.ice_connection_receiving_timeout = 1800;
  config.ice_unwritable_timeout = 2000;
  config.ice_unwritable_min_checks = 3;
}

}  // namespace remote_desktop
