#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace net {
class StreamSocket;
}

namespace remote_desktop {
// Takes the TCP socket bound to the ICE candidate's local interface. The
// original TURN hostname is used for SNI and certificate verification.
std::unique_ptr<net::StreamSocket> MakeTurnTlsStream(
    std::unique_ptr<net::StreamSocket> tcp,
    std::string hostname,
    uint16_t port);
}  // namespace remote_desktop
