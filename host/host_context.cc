#include "remote_desktop/host/host_context.h"
#include "base/functional/callback_helpers.h"
#include "remote_desktop/shared/network_context.h"
#include "remote_desktop/shared/signaling_url_loader.h"
#include "net/ssl/client_cert_store.h"
#include "remoting/base/auto_thread_task_runner.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/transitional_url_loader_factory_owner.h"

namespace remote_desktop {
namespace {
class HostContext final : public remoting::ChromotingHostContext {
 public:
  HostContext(std::unique_ptr<ChromotingHostContext> upstream,
              scoped_refptr<NetworkContext> network, std::string endpoint)
      // The upstream UI runner is the join token for the worker threads.
      // Session callbacks may retain a UI runner beyond worker shutdown.
      : ChromotingHostContext(base::MakeRefCounted<remoting::AutoThreadTaskRunner>(
                                  upstream->ui_task_runner()->task_runner(), base::DoNothing()),
                              upstream->file_task_runner(),
                              upstream->input_task_runner(),
                              upstream->network_task_runner(),
                              upstream->video_capture_task_runner()),
        upstream_(std::move(upstream)),
        network_(std::move(network)), endpoint_(std::move(endpoint)) {}
  ~HostContext() override {
    if (factory_)
      network_task_runner()->DeleteSoon(FROM_HERE, std::move(factory_));
  }
  std::unique_ptr<ChromotingHostContext> Copy() override {
    return std::make_unique<HostContext>(upstream_->Copy(), network_, endpoint_);
  }
  std::unique_ptr<net::ClientCertStore> CreateClientCertStore() const override {
    return upstream_->CreateClientCertStore();
  }
  CreateClientCertStoreCallback create_client_cert_store_callback()
      const override {
    return upstream_->create_client_cert_store_callback();
  }
  void set_create_client_cert_store_callback(
      CreateClientCertStoreCallback cb) override {
    upstream_->set_create_client_cert_store_callback(std::move(cb));
  }
  scoped_refptr<net::URLRequestContextGetter> url_request_context_getter()
      const override {
    return network_;
  }
  scoped_refptr<network::SharedURLLoaderFactory> url_loader_factory() override {
    DCHECK(network_task_runner()->BelongsToCurrentThread());
    if (!factory_)
      factory_ = std::make_unique<network::TransitionalURLLoaderFactoryOwner>(
          network_, true);
    return CreateSignalingUrlLoader(factory_->GetURLLoaderFactory(), endpoint_);
  }

 private:
  std::unique_ptr<ChromotingHostContext> upstream_;
  scoped_refptr<NetworkContext> network_;
  const std::string endpoint_;
  std::unique_ptr<network::TransitionalURLLoaderFactoryOwner> factory_;
};
}  // namespace
std::unique_ptr<remoting::ChromotingHostContext> WithSignalingContext(
    std::unique_ptr<remoting::ChromotingHostContext> upstream,
    std::string der, std::string endpoint) {
  auto net = base::MakeRefCounted<NetworkContext>(
      upstream->network_task_runner(), std::move(der));
  return std::make_unique<HostContext>(std::move(upstream), std::move(net), std::move(endpoint));
}
}  // namespace remote_desktop
