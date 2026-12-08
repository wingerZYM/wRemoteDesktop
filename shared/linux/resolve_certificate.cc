#include "remote_desktop/shared/tls.h"

#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include "base/functional/bind.h"
#include <poll.h>
#include <sys/socket.h>

#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "build/build_config.h"
#include "base/posix/eintr_wrapper.h"
#include "net/base/ip_endpoint.h"
#include "net/base/sockaddr_storage.h"

namespace remote_desktop {
namespace {
base::ScopedFD Connect(const net::IPEndPoint& endpoint) {
#if BUILDFLAG(IS_MAC)
  base::ScopedFD fd(socket(endpoint.GetSockAddrFamily(), SOCK_STREAM, 0));
  const int one = 1;
  if (!fd.is_valid() || !base::SetCloseOnExec(fd.get()) ||
      !base::SetNonBlocking(fd.get()) ||
      setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0)
    return {};
#else
  base::ScopedFD fd(socket(endpoint.GetSockAddrFamily(), SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
#endif
  net::SockaddrStorage address;
  if (!fd.is_valid() || !endpoint.ToSockAddr(address.addr(), &address.addr_len))
    return {};
  if (connect(fd.get(), address.addr(), address.addr_len) < 0) {
    if (errno != EINPROGRESS)
      return {};
    pollfd ready{fd.get(), POLLOUT, 0};
    int error = 0;
    socklen_t size = sizeof(error);
    if (HANDLE_EINTR(poll(&ready, 1, 2200)) <= 0 ||
        getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &error, &size) < 0 || error)
      return {};
  }
  timeval timeout{3, 0};
  if (fcntl(fd.get(), F_SETFL, 0) < 0 ||
      setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
      setsockopt(fd.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0)
    return {};
  return fd;
}
}  // namespace

bool ConnectServiceSocket(const net::IPEndPoint& endpoint, ServiceConnection& connection) {
  auto fd = Connect(endpoint);
  if (!fd.is_valid() || !SSL_set_fd(connection.ssl.get(), fd.get()))
    return false;
  connection.close_socket.ReplaceClosure(base::BindOnce([](base::ScopedFD) {}, std::move(fd)));
  return true;
}
}  // namespace remote_desktop
