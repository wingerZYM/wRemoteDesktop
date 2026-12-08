#pragma once
#include "base/functional/callback_helpers.h"
#include "base/containers/span.h"
#include <memory>
#include <string>
#include <vector>
#include <optional>
#include <string_view>
#include "remote_desktop/shared/invitation.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"
namespace net { class IPEndPoint; }

namespace remote_desktop {
inline constexpr int kHostLeaseSeconds = 30;
inline constexpr int kHostRenewSeconds = 5;

struct Identity {
  Identity();
  Identity(Identity&&) noexcept;
  Identity& operator=(Identity&&) noexcept;
  ~Identity();

  bssl::UniquePtr<SSL_CTX> tls;
  std::string der, pin;
};
std::string Fingerprint(std::string_view der);
std::optional<Identity> CreateIdentity(
    const std::vector<std::string>& addresses, std::vector<uint8_t>& private_key);
std::optional<Identity> LoadIdentity(std::string der, base::span<const uint8_t> private_key);
struct ServiceConnection {
  ServiceConnection();
  ~ServiceConnection();

  base::ScopedClosureRunner close_socket;
  bssl::UniquePtr<SSL> ssl;
  std::string endpoint, der;
  ServerTrust trust = ServerTrust::kPinned;
  int Post(std::string_view path, std::string_view token, std::string_view body,
           std::string& response);
};
// Platform socket lifetime and timeouts; TLS and peer verification are shared.
bool ConnectServiceSocket(const net::IPEndPoint& endpoint, ServiceConnection& connection);
bool LoadSessionIcePolicy(const Invitation& profile, std::string_view token);
std::optional<Invitation> ReadServiceProfile();
std::unique_ptr<ServiceConnection> ConnectService(const Invitation& profile, std::string_view& error);
}  // namespace remote_desktop
