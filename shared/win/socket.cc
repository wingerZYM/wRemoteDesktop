#include "remote_desktop/shared/win/socket.h"

#include <ws2tcpip.h>
#include <limits>
#include "net/base/ip_endpoint.h"
#include "net/base/sockaddr_storage.h"

namespace remote_desktop {
bool ConnectTcp(SOCKET sock, const net::IPEndPoint& endpoint) {
  net::SockaddrStorage address;
  if (!endpoint.ToSockAddr(address.addr(), &address.addr_len))
    return false;
  u_long mode = 1;
  if (ioctlsocket(sock, FIONBIO, &mode))
    return false;
  if (connect(sock, address.addr(), address.addr_len) != 0) {
    if (WSAGetLastError() != WSAEWOULDBLOCK)
      return false;
    WSAPOLLFD fd{sock, POLLWRNORM, 0};
    int err = 0, size = sizeof(err);
    if (WSAPoll(&fd, 1, 2200) <= 0 ||
        getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err),
                   &size) ||
        err)
      return false;
  }
  mode = 0;
  return ioctlsocket(sock, FIONBIO, &mode) == 0 && SetSocketTimeout(sock, 3000);
}
bool SetSocketTimeout(SOCKET sock, DWORD ms) {
  return !setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<char*>(&ms), sizeof(ms)) &&
         !setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO,
                     reinterpret_cast<char*>(&ms), sizeof(ms));
}
bool AttachSocket(SSL* ssl, SOCKET s) {
  return s <= static_cast<SOCKET>(std::numeric_limits<int>::max()) &&
         SSL_set_fd(ssl, static_cast<int>(s)) == 1;
}
}  // namespace remote_desktop
