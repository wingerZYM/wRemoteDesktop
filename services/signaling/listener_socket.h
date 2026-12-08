#pragma once

#include <string>

#include "net/socket/socket_descriptor.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"

namespace net { class IPEndPoint; }

namespace remote_desktop::listener {

using net::SocketDescriptor;

SocketDescriptor Listen(const net::IPEndPoint& endpoint, int& assigned_port);
SocketDescriptor Accept(SocketDescriptor listener, std::string& source);
void Shutdown(SocketDescriptor socket);
void Close(SocketDescriptor socket);
int WaitForRead(SocketDescriptor socket, int milliseconds);
bool EnableLeaseKeepAlive(SocketDescriptor socket);
int Read(SocketDescriptor socket, char* data, int size);
int Write(SocketDescriptor socket, const char* data, int size);
bool SetTimeouts(SocketDescriptor socket);
bool AttachClient(SSL* ssl, SocketDescriptor socket);

}  // namespace remote_desktop::listener
