#include "remote_desktop/shared/signaling_url_loader.h"

#include <string>
#include <utility>

#include "base/memory/self_deleting.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/net_errors.h"
#include "remoting/base/service_urls.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/self_deleting_url_loader_factory.h"
#include "services/network/public/cpp/url_loader_completion_status.h"
#include "services/network/public/cpp/wrapper_shared_url_loader_factory.h"
#include "url/gurl.h"

namespace remote_desktop {
namespace {
class SignalingUrlLoader final : public network::SelfDeletingURLLoaderFactory {
 public:
  SignalingUrlLoader(mojo::PendingReceiver<network::mojom::URLLoaderFactory> receiver,
                     scoped_refptr<network::SharedURLLoaderFactory> network_factory,
                     std::string_view endpoint, base::SelfDeletingPassKey key)
      : SelfDeletingURLLoaderFactory(std::move(receiver), key),
        network_(std::move(network_factory)),
        endpoint_("https://" + std::string(endpoint)),
        ftl_("https://" + remoting::ServiceUrls::GetInstance()->ftl_server_endpoint()),
        directory_("https://" + remoting::ServiceUrls::GetInstance()->remoting_server_endpoint()) {}

  void CreateLoaderAndStart(
      mojo::PendingReceiver<network::mojom::URLLoader> loader, int32_t request_id,
      uint32_t options, const network::ResourceRequest& request,
      mojo::PendingRemote<network::mojom::URLLoaderClient> client,
      const net::MutableNetworkTrafficAnnotationTag& annotation) override {
    const GURL origin = request.url.GetWithEmptyPath();
    if (!endpoint_.is_valid() || (origin != ftl_ && origin != directory_)) {
      mojo::Remote<network::mojom::URLLoaderClient>(std::move(client))->OnComplete(
          network::URLLoaderCompletionStatus(net::ERR_BLOCKED_BY_CLIENT));
      return;
    }
    // Change the origin before any network I/O. Keep the protobuf upload,
    // request headers and path intact. A redirect must not change this peer.
    GURL::Replacements replacements;
    replacements.SetHostStr(endpoint_.host());
    replacements.SetPortStr(endpoint_.port());
    network::ResourceRequest routed(request);
    routed.url = request.url.ReplaceComponents(replacements);
    routed.redirect_mode = network::mojom::RedirectMode::kError;
    network_->CreateLoaderAndStart(std::move(loader), request_id, options,
                                   routed, std::move(client), annotation);
  }

 private:
  ~SignalingUrlLoader() override = default;
  scoped_refptr<network::SharedURLLoaderFactory> network_;
  const GURL endpoint_, ftl_, directory_;
};
}  // namespace

scoped_refptr<network::SharedURLLoaderFactory> CreateSignalingUrlLoader(
    scoped_refptr<network::SharedURLLoaderFactory> network_factory,
    std::string_view endpoint) {
  mojo::PendingRemote<network::mojom::URLLoaderFactory> remote;
  base::MakeSelfDeleting<SignalingUrlLoader>(remote.InitWithNewPipeAndPassReceiver(),
                                            std::move(network_factory), endpoint);
  return base::MakeRefCounted<network::WrapperSharedURLLoaderFactory>(std::move(remote));
}
}  // namespace remote_desktop
