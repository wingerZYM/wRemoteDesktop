#include "remote_desktop/shared/tls.h"

#include <climits>
#include "base/base64url.h"
#include "base/rand_util.h"
#include "base/time/time.h"
#include "crypto/hash.h"
#include "crypto/keypair.h"
#include "base/compiler_specific.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "net/base/ip_address.h"
#include "net/cert/x509_util.h"

#include "third_party/boringssl/src/include/openssl/x509.h"

namespace remote_desktop {
Identity::Identity() = default;
Identity::Identity(Identity&&) noexcept = default;
Identity& Identity::operator=(Identity&&) noexcept = default;
Identity::~Identity() = default;

std::string Fingerprint(std::string_view der) {
  std::string pin;
  base::Base64UrlEncode(crypto::hash::Sha256(der),
                        base::Base64UrlEncodePolicy::OMIT_PADDING, &pin);
  return pin;
}
std::optional<Identity> CreateIdentity(
    const std::vector<std::string>& addresses, std::vector<uint8_t>& private_key) {
  bssl::ScopedCBB san;
  CBB sequence;
  if (!CBB_init(san.get(), 64) ||
      !CBB_add_asn1(san.get(), &sequence, CBS_ASN1_SEQUENCE))
    return {};
  for (const auto& name : addresses) {
    if (!IsValidServiceHost(name))
      return {};
    auto ip = net::IPAddress::FromIPLiteral(name);
    auto bytes = ip ? ip->bytes().span() : base::as_byte_span(name);
    CBB entry;
    if (!CBB_add_asn1(&sequence, &entry, CBS_ASN1_CONTEXT_SPECIFIC | (ip ? 7 : 2)) ||
        !CBB_add_bytes(&entry, bytes.data(), bytes.size()) || !CBB_flush(&sequence))
      return {};
  }
  if (!CBB_flush(san.get()))
    return {};
  constexpr uint8_t san_oid[] = {0x55, 0x1d, 0x11};
  constexpr uint8_t constraints_oid[] = {0x55, 0x1d, 0x13};
  constexpr uint8_t end_entity[] = {0x30, 0};
  constexpr uint8_t eku_oid[] = {0x55, 0x1d, 0x25};
  constexpr uint8_t server_auth[] = {0x30, 10, 6, 8, 0x2b, 6, 1, 5, 5, 7, 3, 1};
  // SAFETY: CBB_data and CBB_len describe the same finalized SAN buffer.
  const auto san_bytes = UNSAFE_BUFFERS(
      base::span(CBB_data(san.get()), CBB_len(san.get())));
  std::vector<net::x509_util::Extension> extensions{
      {san_oid, false, san_bytes},
      {constraints_oid, true, end_entity},
      {eku_oid, false, server_auth}};
  auto key = crypto::keypair::PrivateKey::GenerateEcP256();
  auto now = base::Time::Now();
  std::string der;
  if (!net::x509_util::CreateSelfSignedCert(
          key.key(), net::x509_util::DIGEST_SHA256, "CN=Remote Desktop Signaling",
          base::RandInt(1, INT_MAX), now - base::Minutes(5),
          now + base::Days(365), extensions, &der))
    return {};
  private_key = key.ToPrivateKeyInfo();
  return LoadIdentity(std::move(der), private_key);
}

std::optional<Identity> LoadIdentity(std::string der, base::span<const uint8_t> private_key) {
  auto key = crypto::keypair::PrivateKey::FromPrivateKeyInfo(private_key);
  if (!key)
    return {};
  Identity id;
  id.der = std::move(der);
  id.tls.reset(SSL_CTX_new(TLS_method()));
  if (!id.tls || !SSL_CTX_set_min_proto_version(id.tls.get(), TLS1_2_VERSION) ||
      !SSL_CTX_use_certificate_ASN1(
          id.tls.get(), id.der.size(),
          reinterpret_cast<const uint8_t*>(id.der.data())) ||
      !SSL_CTX_use_PrivateKey(id.tls.get(), key->key()) ||
      !SSL_CTX_check_private_key(id.tls.get()))
    return {};
  id.pin = Fingerprint(id.der);
  return id;
}
}  // namespace remote_desktop
