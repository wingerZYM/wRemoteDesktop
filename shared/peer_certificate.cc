#include "remote_desktop/shared/peer_certificate.h"

#include "base/containers/span.h"
#include "base/time/time.h"
#include "net/cert/x509_certificate.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/shared/tls.h"
#include "third_party/boringssl/src/include/openssl/pool.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"

namespace remote_desktop {
std::string VerifyPeerCertificate(SSL* ssl, std::string_view addr,
                                  std::string_view pin, std::string_view& error) {
  error = "CERT_INVALID";
  std::string der;
  const auto* chain = SSL_get0_peer_certificates(ssl);
  if (chain && sk_CRYPTO_BUFFER_num(chain)) {
    const auto* leaf = sk_CRYPTO_BUFFER_value(chain, 0);
    der.assign(reinterpret_cast<const char*>(CRYPTO_BUFFER_data(leaf)),
               CRYPTO_BUFFER_len(leaf));
    if (!EqualSecret(Fingerprint(der), pin)) {
      error = "PIN_MISMATCH";
      return {};
    }
    auto cert = net::X509Certificate::CreateFromBytes(base::as_byte_span(der));
    if (!cert || cert->valid_start() > base::Time::Now() ||
        cert->HasExpired() || !cert->VerifyNameMatch(addr))
      der.clear();
  }
  return der;
}
}  // namespace remote_desktop
