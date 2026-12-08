#include "remote_desktop/services/signaling/listener_socket.h"

#include "build/build_config.h"
#include "net/base/ip_endpoint.h"

#if BUILDFLAG(IS_WIN)
#include <ws2tcpip.h>
#include <mstcpip.h>
#include "remote_desktop/shared/win/socket.h"
#else
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include "base/posix/eintr_wrapper.h"
#endif

namespace remote_desktop::listener {

void Close(SocketDescriptor socket) {
#if BUILDFLAG(IS_WIN)
  closesocket(socket);
#else
  close(socket);
#endif
}

void Shutdown(SocketDescriptor socket) {
#if BUILDFLAG(IS_WIN)
  shutdown(socket, SD_BOTH);
#else
  shutdown(socket, SHUT_RDWR);
#endif
}

int WaitForRead(SocketDescriptor socket, int milliseconds) {
#if BUILDFLAG(IS_WIN)
  WSAPOLLFD event{socket, POLLRDNORM, 0};
  return WSAPoll(&event, 1, milliseconds);
#else
  pollfd event{socket, POLLIN, 0};
  return HANDLE_EINTR(poll(&event, 1, milliseconds));
#endif
}

SocketDescriptor Listen(const net::IPEndPoint& endpoint, int& assigned_port) {
#if BUILDFLAG(IS_WIN)
  SocketDescriptor fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#else
  SocketDescriptor fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
#endif
  if (fd == net::kInvalidSocket)
    return fd;
  int on = 1;
#if BUILDFLAG(IS_WIN)
  int configured = setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                              reinterpret_cast<const char*>(&on), sizeof(on));
  int length = sizeof(sockaddr_in);
#else
  int configured = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
  socklen_t length = sizeof(sockaddr_in);
#endif
  sockaddr_in address{};
  auto* addr = reinterpret_cast<sockaddr*>(&address);
  if (configured || !endpoint.ToSockAddr(addr, &length) || bind(fd, addr, length) || listen(fd, 32) ||
      getsockname(fd, addr, &length)) {
    Close(fd);
    return net::kInvalidSocket;
  }
  assigned_port = ntohs(address.sin_port);
  return fd;
}

SocketDescriptor Accept(SocketDescriptor listener, std::string& source) {
  sockaddr_in address{};
  auto* addr = reinterpret_cast<sockaddr*>(&address);
#if BUILDFLAG(IS_WIN)
  int length = sizeof(address);
  SocketDescriptor fd = accept(listener, addr, &length);
#else
  socklen_t length = sizeof(address);
  SocketDescriptor fd = HANDLE_EINTR(accept4(listener, addr, &length, SOCK_CLOEXEC));
#endif
  if (fd != net::kInvalidSocket) {
    net::IPEndPoint peer;
    if (!peer.FromSockAddr(addr, length)) {
      Close(fd);
      return net::kInvalidSocket;
    }
    source = peer.address().ToString();
  }
  return fd;
}

bool SetTimeouts(SocketDescriptor socket) {
#if BUILDFLAG(IS_WIN)
  return SetSocketTimeout(socket, 4000);
#else
  timeval timeout{4, 0};
  return setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
         setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) == 0;
#endif
}

int Read(SocketDescriptor socket, char* data, int size) {
#if BUILDFLAG(IS_WIN)
  return recv(socket, data, size, 0);
#else
  return HANDLE_EINTR(recv(socket, data, size, 0));
#endif
}

int Write(SocketDescriptor socket, const char* data, int size) {
#if BUILDFLAG(IS_WIN)
  return send(socket, data, size, 0);
#else
  return HANDLE_EINTR(send(socket, data, size, MSG_NOSIGNAL));
#endif
}

bool AttachClient(SSL* ssl, SocketDescriptor socket) {
#if BUILDFLAG(IS_WIN)
  return AttachSocket(ssl, socket);
#else
  return SSL_set_fd(ssl, socket) == 1;
#endif
}

bool EnableLeaseKeepAlive(SocketDescriptor socket) {
#if BUILDFLAG(IS_WIN)
  tcp_keepalive keepalive{1, 30000, 5000};
  DWORD returned = 0;
  return WSAIoctl(socket, SIO_KEEPALIVE_VALS, &keepalive, sizeof(keepalive),
                  nullptr, 0, &returned, nullptr, nullptr) == 0;
#else
  int on = 1, idle = 30, interval = 5;
  return setsockopt(socket, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on)) == 0 &&
         setsockopt(socket, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle)) == 0 &&
         setsockopt(socket, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval)) == 0;
#endif
}

}  // namespace remote_desktop::listener
