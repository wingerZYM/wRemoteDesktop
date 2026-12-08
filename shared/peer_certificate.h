#pragma once

#include <string>
#include <string_view>

#include "third_party/boringssl/src/include/openssl/base.h"

namespace remote_desktop {
// Called immediately after the probe handshake, before any invitation credentials are sent.
std::string VerifyPeerCertificate(SSL* ssl, std::string_view addr,
                                  std::string_view pin, std::string_view& error);
}  // namespace remote_desktop
