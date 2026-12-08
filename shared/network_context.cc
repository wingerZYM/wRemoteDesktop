#include "base/check.h"
#include "remote_desktop/shared/network_context.h"
#include "net/base/net_errors.h"
#include "net/cert/cert_verifier.h"
#include "net/cert/cert_verify_result.h"
#include "net/cert/x509_util.h"
#include "net/proxy_resolution/configured_proxy_resolution_service.h"
#include "net/url_request/url_request_context.h"
#include "net/url_request/url_request_context_builder.h"
#include "third_party/boringssl/src/pki/parsed_certificate.h"

namespace remote_desktop {
namespace {
// Enforce the out-of-band pin on every HTTPS connection, including reconnects.
// Chromium still checks the certificate's name, lifetime and usage.
class PinnedVerifier final : public net::CertVerifier {
 public:
  explicit PinnedVerifier(std::string der) : der_(std::move(der)) {
    net::CertVerifyProc::InstanceParams params;
    auto& leaf = params.additional_trust_leafs.emplace_back();
    leaf.certificate = net::x509_util::CreateParsedCertificate(
        net::x509_util::CreateCryptoBuffer(der_), nullptr);
    CHECK(leaf.certificate);
    verifier_ = CreateDefaultWithoutCaching(nullptr);
    verifier_->UpdateVerifyProcData(nullptr, {}, params);
  }
  int Verify(const RequestParams& params,
             net::CertVerifyResult* result,
             net::CompletionOnceCallback cb,
             std::unique_ptr<Request>* req,
             const net::NetLogWithSource& log) override {
    if (net::x509_util::CryptoBufferAsStringPiece(
            params.certificate()->cert_buffer()) != der_) {
      req->reset();
      result->Reset();
      result->verified_cert = params.certificate();
      result->cert_status = net::CERT_STATUS_AUTHORITY_INVALID;
      return net::ERR_CERT_AUTHORITY_INVALID;
    }
    return verifier_->Verify(params, result, std::move(cb), req, log);
  }
  void Verify2QwacBinding(
      const std::string& binding,
      const std::string& hostname,
      const scoped_refptr<net::X509Certificate>& cert,
      base::OnceCallback<void(const scoped_refptr<net::X509Certificate>&)> cb,
      const net::NetLogWithSource& log) override {
    verifier_->Verify2QwacBinding(binding, hostname, cert, std::move(cb), log);
  }
  void SetConfig(const Config& config) override {
    verifier_->SetConfig(config);
  }
  void AddObserver(Observer* observer) override {
    verifier_->AddObserver(observer);
  }
  void RemoveObserver(Observer* observer) override {
    verifier_->RemoveObserver(observer);
  }

 private:
  std::string der_;
  std::unique_ptr<net::CertVerifierWithUpdatableProc> verifier_;
};
}  // namespace
NetworkContext::NetworkContext(
    scoped_refptr<base::SingleThreadTaskRunner> runner,
    std::string der)
    : runner_(std::move(runner)), der_(std::move(der)) {}
NetworkContext::~NetworkContext() = default;
scoped_refptr<base::SingleThreadTaskRunner>
NetworkContext::GetNetworkTaskRunner() const {
  return runner_;
}
net::URLRequestContext* NetworkContext::GetURLRequestContext() {
  DCHECK(runner_->BelongsToCurrentThread());
  if (!context_) {
    net::URLRequestContextBuilder builder;
    builder.DisableHttpCache();
    builder.set_proxy_resolution_service(
        net::ConfiguredProxyResolutionService::CreateDirect());
    if (!der_.empty())
      builder.SetCertVerifier(std::make_unique<PinnedVerifier>(der_));
    context_ = builder.Build();
  }
  return context_.get();
}
}  // namespace remote_desktop
