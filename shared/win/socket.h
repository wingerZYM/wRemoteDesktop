#pragma once

#include <winsock2.h>

#include "third_party/boringssl/src/include/openssl/ssl.h"

namespace net { class IPEndPoint; }

namespace remote_desktop {

bool ConnectTcp(SOCKET socket, const net::IPEndPoint& endpoint);
bool SetSocketTimeout(SOCKET socket, DWORD milliseconds);
bool AttachSocket(SSL* ssl, SOCKET socket);

}  // namespace remote_desktop
