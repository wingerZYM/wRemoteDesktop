#include "remote_desktop/shared/turn_tls_stream.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "net/base/host_port_pair.h"
#include "net/base/net_errors.h"
#include "net/http/http_network_session.h"
#include "net/http/http_transaction_factory.h"
#include "net/ssl/ssl_config.h"
#include "net/url_request/url_request_context.h"
#include "remote_desktop/shared/network_context.h"
#include "remote_desktop/shared/turn_ssl_client_socket.h"

namespace remote_desktop {
namespace {
class TurnTlsStream final : public net::StreamSocket {
 public:
  TurnTlsStream(std::unique_ptr<net::StreamSocket> tcp,
                net::HostPortPair server)
      : socket_(std::move(tcp)), server_(std::move(server)) {}

  int Connect(net::CompletionOnceCallback callback) override {
    if (tls_started_) {
      return socket_->Connect(std::move(callback));
    }
    auto [async, sync] = base::SplitOnceCallback(std::move(callback));
    int rv = socket_->Connect(base::BindOnce(&TurnTlsStream::OnTcpConnected,
                                             base::Unretained(this),
                                             std::move(async)));
    return rv == net::OK ? StartTls(std::move(sync)) : rv;
  }

  void Disconnect() override { socket_->Disconnect(); }
  bool IsConnected() const override {
    return tls_started_ && socket_->IsConnected();
  }
  bool IsConnectedAndIdle() const override {
    return IsConnected() && socket_->IsConnectedAndIdle();
  }
  int GetPeerAddress(net::IPEndPoint* address) const override {
    return socket_->GetPeerAddress(address);
  }
  int GetLocalAddress(net::IPEndPoint* address) const override {
    return socket_->GetLocalAddress(address);
  }
  const net::NetLogWithSource& NetLog() const override {
    return socket_->NetLog();
  }
  bool WasEverUsed() const override { return socket_->WasEverUsed(); }
  net::NextProto GetNegotiatedProtocol() const override {
    return socket_->GetNegotiatedProtocol();
  }
  bool GetSSLInfo(net::SSLInfo* info) override {
    return socket_->GetSSLInfo(info);
  }
  int64_t GetTotalReceivedBytes() const override {
    return socket_->GetTotalReceivedBytes();
  }
  void ApplySocketTag(const net::SocketTag& tag) override {
    socket_->ApplySocketTag(tag);
  }
  int SetReceiveBufferSize(int32_t size) override {
    return socket_->SetReceiveBufferSize(size);
  }
  int SetSendBufferSize(int32_t size) override {
    return socket_->SetSendBufferSize(size);
  }
  int Read(net::IOBuffer* buf,
           int len,
           net::CompletionOnceCallback cb) override {
    return socket_->Read(buf, len, std::move(cb));
  }
  int Write(net::IOBuffer* buf,
            int len,
            net::CompletionOnceCallback cb,
            const net::NetworkTrafficAnnotationTag& annotation) override {
    return socket_->Write(buf, len, std::move(cb), annotation);
  }

 private:
  int StartTls(net::CompletionOnceCallback cb) {
    // A TURN server has its own identity, independent of a pinned signaling
    // server. Use Chromium's normal PKI verifier with the advertised DNS name.
    context_ = base::MakeRefCounted<NetworkContext>(
        base::SingleThreadTaskRunner::GetCurrentDefault(), std::string());
    auto* session = context_->GetURLRequestContext()
                        ->http_transaction_factory()
                        ->GetSession();
    socket_ = std::make_unique<net::TurnSSLClientSocket>(
        session->ssl_client_context(), std::move(socket_), server_,
        net::SSLConfig());
    tls_started_ = true;
    return socket_->Connect(std::move(cb));
  }
  void OnTcpConnected(net::CompletionOnceCallback cb, int rv) {
    if (rv != net::OK) {
      std::move(cb).Run(rv);
      return;
    }
    auto [async, sync] = base::SplitOnceCallback(std::move(cb));
    rv = StartTls(std::move(async));
    if (rv != net::ERR_IO_PENDING) {
      std::move(sync).Run(rv);
    }
  }

  scoped_refptr<NetworkContext> context_;  // Outlives its SSL socket.
  std::unique_ptr<net::StreamSocket> socket_;
  const net::HostPortPair server_;
  bool tls_started_ = false;
};
}  // namespace

std::unique_ptr<net::StreamSocket> MakeTurnTlsStream(
    std::unique_ptr<net::StreamSocket> tcp,
    std::string hostname,
    uint16_t port) {
  return std::make_unique<TurnTlsStream>(
      std::move(tcp), net::HostPortPair(std::move(hostname), port));
}
}  // namespace remote_desktop
