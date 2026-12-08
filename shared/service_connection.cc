#include "remote_desktop/shared/tls.h"

#include "net/base/address_list.h"
#include "net/base/net_errors.h"
#include "remote_desktop/shared/public_http.h"
#include "net/base/sys_addrinfo.h"
#include "net/http/http_util.h"
#include "remote_desktop/shared/peer_certificate.h"

#include <atomic>

#include "build/build_config.h"
#if BUILDFLAG(IS_MAC)
#include "base/apple/bundle_locations.h"
#endif
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"

namespace remote_desktop {
ServiceConnection::ServiceConnection() = default;
ServiceConnection::~ServiceConnection() = default;

namespace {
std::atomic_bool relay_only{false};

net::AddressList Resolve(const std::string& host, int port) {
  if (auto ip = net::IPAddress::FromIPLiteral(host))
    return net::AddressList::CreateFromIPAddress(*ip, port);
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* result = nullptr;
  if (::getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || !result)
    return {};
  std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> addresses(result, &::freeaddrinfo);
  return net::AddressList::CopyWithPort(net::AddressList::CreateFromAddrinfo(addresses.get()), port);
}

// The pinned control channel expects a bounded HTTP/1.1 response with one
// explicit length. Chromium handles the separate protobuf streaming channel.
std::optional<size_t> ReadContentLength(std::string_view fields) {
  std::optional<size_t> length;
  while (!fields.empty()) {
    const size_t end = fields.find("\r\n");
    if (end == fields.npos)
      return std::nullopt;
    const auto line = fields.substr(0, end);
    fields.remove_prefix(end + 2);
    const auto colon = line.find(':');
    if (colon == line.npos || !net::HttpUtil::IsValidHeaderName(line.substr(0, colon)))
      return std::nullopt;
    const auto name = line.substr(0, colon);
    if (base::EqualsCaseInsensitiveASCII(name, "Transfer-Encoding"))
      return std::nullopt;
    if (!base::EqualsCaseInsensitiveASCII(name, "Content-Length"))
      continue;
    const auto value = base::TrimString(line.substr(colon + 1), " \t",
                                        base::TRIM_ALL);
    size_t parsed;
    if (length || value.empty() ||
        value.find_first_not_of("0123456789") != value.npos ||
        !base::StringToSizeT(value, &parsed) || parsed > 256) {
      return std::nullopt;
    }
    length = parsed;
  }
  return length;
}
}  // namespace

std::unique_ptr<ServiceConnection> ConnectService(const Invitation& invite,
                                                   std::string_view& error) {
  error = "UNREACHABLE";
  if (invite.trust == ServerTrust::kPublicPki) {
    for (const auto& host : invite.addresses) {
      auto connection = std::make_unique<ServiceConnection>();
      connection->endpoint = host + ":" + base::NumberToString(invite.port);
      connection->trust = invite.trust;
      std::string response;
      int status = connection->Post("/assist/probe", {}, {}, response);
      if (status == 200 && response == "RD")
        return connection;
      if (net::IsCertificateError(status))
        error = "CERT_INVALID";
    }
    return {};
  }
  bssl::UniquePtr<SSL_CTX> ctx(SSL_CTX_new(TLS_method()));
  if (!ctx || !SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION))
    return {};
  for (const auto& host : invite.addresses) {
    for (const auto& endpoint : Resolve(host, invite.port)) {
      auto connection = std::make_unique<ServiceConnection>();
      connection->ssl.reset(SSL_new(ctx.get()));
      SSL* ssl = connection->ssl.get();
      if (!ssl || (!net::IPAddress::FromIPLiteral(host) &&
                   !SSL_set_tlsext_host_name(ssl, host.c_str())) ||
          !ConnectServiceSocket(endpoint, *connection) || SSL_connect(ssl) != 1)
        continue;
      // Authenticate the configured host, never the address returned by DNS.
      connection->der = VerifyPeerCertificate(ssl, host, invite.pin, error);
      if (!connection->der.empty()) {
        connection->endpoint = host + ":" + base::NumberToString(invite.port);
        return connection;
      }
    }
  }
  return {};
}

bool UseRelayOnly() {
  return relay_only.load();
}

bool LoadSessionIcePolicy(const Invitation& profile, std::string_view token) {
  std::string_view error;
  auto connection = ConnectService(profile, error);
  if (!connection)
    return false;
  std::string policy;
  const int status = connection->Post("/assist/ice-policy", token, {}, policy);
  // Older brokers reject unknown requests before peer registration (403),
  // and use 404 afterwards. A current broker returns 401 for an invalid token
  // and also requires both policy acknowledgments before forced-relay signaling.
  if (status == 403 || status == 404) {
    policy = "all";
  } else if (status != 200) {
    return false;
  }
  if (policy != "all" && policy != "relay")
    return false;
  relay_only.store(policy == "relay");
  return true;
}

std::optional<Invitation> ReadServiceProfile() {
  const auto& command = *base::CommandLine::ForCurrentProcess();
  if (command.HasSwitch(kSignalingServerSwitch))
    return Invitation::FromPublicEndpoint(command.GetSwitchValueASCII(kSignalingServerSwitch));

  const bool explicit_file = command.HasSwitch(kSignalingConfigSwitch);
  base::FilePath path;
  if (explicit_file) {
    path = command.GetSwitchValuePath(kSignalingConfigSwitch);
    if (path.empty() || path.ReferencesParent())
      return std::nullopt;
  } else {
#if BUILDFLAG(IS_MAC)
    path = base::apple::MainBundlePath().DirName().AppendASCII("signaling.conf");
#else
    if (!base::PathService::Get(base::FILE_EXE, &path))
      return {};
    path = path.DirName().AppendASCII("signaling.conf");
#endif
  }
  base::File file(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) {
    // Only a missing optional sidecar selects the built-in service.
    if (!explicit_file && file.error_details() == base::File::FILE_ERROR_NOT_FOUND &&
        !base::PathExists(path) && !base::IsLink(path))
      return Invitation::FromPublicEndpoint("wrd.alundra.uk:443");
    return std::nullopt;
  }
  char data[513];
  auto size = file.ReadAtCurrentPos(base::as_writable_byte_span(data));
  if (!size || *size == sizeof(data))
    return std::nullopt;
  return Invitation::ParseService(base::as_string_view(base::span(data).first(*size)));
}

int ServiceConnection::Post(std::string_view path, std::string_view token,
                            std::string_view body, std::string& response) {
  if (trust == ServerTrust::kPublicPki)
    return PublicHttpsPost(endpoint, path, token, body, response);
  // Only the broker's small, fixed-length replies are accepted here. Native
  // remoting uses Chromium's HTTP stack for the protobuf and streaming APIs.
  std::string request = "POST " + std::string(path) + " HTTP/1.1\r\nHost: " + endpoint +
      "\r\nContent-Length: " + base::NumberToString(body.size()) + "\r\n";
  if (!token.empty())
    request += "Authorization: Bearer " + std::string(token) + "\r\n";
  request += "\r\n";
  request += body;
  std::string_view remaining(request);
  while (!remaining.empty()) {
    int n = SSL_write(ssl.get(), remaining.data(), remaining.size());
    if (n <= 0)
      return 0;
    remaining.remove_prefix(n);
  }
  std::string bytes;
  char buf[512];
  size_t end;
  while ((end = bytes.find("\r\n\r\n")) == bytes.npos) {
    int n = SSL_read(ssl.get(), buf, sizeof(buf));
    if (n <= 0 || bytes.size() + n > 4096)
      return 0;
    bytes.append(buf, n);
  }
  std::string_view headers(bytes.data(), end + 2);
  const auto first_line = headers.find("\r\n");
  const auto status_line = headers.substr(0, first_line);
  int status;
  if (!status_line.starts_with("HTTP/1.1 ") || status_line.size() < 13 ||
      status_line[12] != ' ' ||
      !base::StringToInt(status_line.substr(9, 3), &status) ||
      status < 100 || status > 599) {
    return 0;
  }
  const auto length = ReadContentLength(headers.substr(first_line + 2));
  if (!length)
    return 0;
  response = bytes.substr(end + 4);
  while (response.size() < *length) {
    int n = SSL_read(ssl.get(), buf, sizeof(buf));
    if (n <= 0)
      return 0;
    response.append(buf, n);
  }
  return response.size() == *length ? status : 0;
}
}  // namespace remote_desktop
