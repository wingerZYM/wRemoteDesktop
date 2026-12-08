#include "remote_desktop/shared/tls.h"

#include "base/functional/bind.h"
#include "net/base/ip_endpoint.h"
#include "remote_desktop/shared/win/socket.h"

namespace remote_desktop {
bool ConnectServiceSocket(const net::IPEndPoint& endpoint, ServiceConnection& connection) {
  SOCKET socket_fd = socket(endpoint.GetSockAddrFamily(), SOCK_STREAM, IPPROTO_TCP);
  if (socket_fd == INVALID_SOCKET)
    return false;
  connection.close_socket.ReplaceClosure(
      base::BindOnce([](SOCKET fd) { closesocket(fd); }, socket_fd));
  return ConnectTcp(socket_fd, endpoint) && AttachSocket(connection.ssl.get(), socket_fd);
}
}  // namespace remote_desktop
