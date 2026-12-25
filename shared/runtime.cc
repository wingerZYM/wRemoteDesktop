#include "remote_desktop/shared/runtime.h"

#include <algorithm>
#include "base/base64url.h"
#include "base/rand_util.h"
#include "net/base/network_interfaces.h"
#include "remote_desktop/shared/diagnostics.h"
#include "third_party/boringssl/src/include/openssl/mem.h"

namespace remote_desktop {
void ReportSessionDiagnostics() {
  if (auto line = diagnostics::WireSnapshot(); !line.empty())
    Status(line);
  if (auto sample = diagnostics::TakePerformanceSample(); !sample.empty())
    Status(sample);
}

std::string Token(size_t bytes) {
  std::string encoded;
  base::Base64UrlEncode(base::RandBytesAsString(bytes),
                        base::Base64UrlEncodePolicy::OMIT_PADDING, &encoded);
  return encoded;
}
bool EqualSecret(std::string_view a, std::string_view b) {
  return a.size() == b.size() &&
         CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}
std::vector<std::string> LocalAddresses() {
  net::NetworkInterfaceList interfaces;
  net::GetNetworkList(&interfaces, net::INCLUDE_HOST_SCOPE_VIRTUAL_INTERFACES);
  std::vector<std::string> addresses;
  for (const auto& iface : interfaces) {
    if (!iface.address.IsIPv4() || iface.address.IsLoopback())
      continue;
    std::string ip = iface.address.ToString();
    if (std::ranges::find(addresses, ip) == addresses.end())
      addresses.push_back(ip);
    if (addresses.size() == 8)
      break;
  }
  if (addresses.empty())
    addresses.emplace_back("127.0.0.1");
  return addresses;
}
}  // namespace remote_desktop
