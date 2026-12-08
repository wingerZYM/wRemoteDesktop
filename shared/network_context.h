#pragma once
#include <memory>
#include <string>
#include "base/task/single_thread_task_runner.h"
#include "net/url_request/url_request_context_getter.h"
namespace net {
class URLRequestContext;
}
namespace remote_desktop {
class NetworkContext final : public net::URLRequestContextGetter {
 public:
  NetworkContext(scoped_refptr<base::SingleThreadTaskRunner> runner,
                 std::string der);
  net::URLRequestContext* GetURLRequestContext() override;
  scoped_refptr<base::SingleThreadTaskRunner> GetNetworkTaskRunner()
      const override;

 private:
  ~NetworkContext() override;
  scoped_refptr<base::SingleThreadTaskRunner> runner_;
  std::string der_;
  std::unique_ptr<net::URLRequestContext> context_;
};
}  // namespace remote_desktop
