#include "remote_desktop/shared/public_http.h"

#include <thread>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/timer/timer.h"
#include "net/base/elements_upload_data_stream.h"
#include "net/base/io_buffer.h"
#include "net/base/net_errors.h"
#include "net/base/upload_bytes_element_reader.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "net/url_request/url_request.h"
#include "net/url_request/url_request_context.h"
#include "remote_desktop/shared/network_context.h"
#include "url/gurl.h"

namespace remote_desktop {
namespace {
constexpr auto kTraffic = net::DefineNetworkTrafficAnnotation(
    "rd_signaling_control", R"(
    semantics {
      sender: "Remote Desktop assistance client"
      description: "Registers and maintains a customer-authorized assistance session."
      trigger: "Opening the host or connecting the viewer using a support code."
      data: "Support code, host admission credential, or temporary session token."
      destination: OTHER
      destination_other: "The signaling service configured by the operator."
    }
    policy {
      cookies_allowed: NO
      setting: "Available while the assistance application is running."
      policy_exception_justification: "Standalone assistance application."
    })");

// Only small control replies use this delegate. The remoting streams use their
// existing URL loader and the same Chromium certificate verification policy.
class ControlReply final : public net::URLRequest::Delegate {
 public:
  void OnSSLCertificateError(net::URLRequest* request, int error,
                             const net::SSLInfo&, bool) override {
    request->CancelWithError(error);
  }
  void OnReceivedRedirect(net::URLRequest* request, const net::RedirectInfo&,
                          bool* defer) override {
    *defer = true;
    request->CancelWithError(net::ERR_UNSAFE_REDIRECT);
  }
  void OnResponseStarted(net::URLRequest* request, int error) override {
    if (error != net::OK) {
      Finish(error);
      return;
    }
    OnReadCompleted(request, request->Read(buffer_.get(), buffer_->size()));
  }
  void OnReadCompleted(net::URLRequest* request, int count) override {
    while (count > 0) {
      if (body.size() + count > 256) {
        Finish(net::ERR_RESPONSE_HEADERS_TOO_BIG);
        return;
      }
      body.append(buffer_->data(), count);
      count = request->Read(buffer_.get(), buffer_->size());
    }
    if (count != net::ERR_IO_PENDING)
      Finish(count == 0 ? request->GetResponseCode() : count);
  }
  void Finish(int result) {
    status = result;
    loop.Quit();
  }
  base::RunLoop loop;
  int status = net::ERR_FAILED;
  std::string body;
 private:
  scoped_refptr<net::IOBufferWithSize> buffer_ =
      base::MakeRefCounted<net::IOBufferWithSize>(512);
};
}  // namespace

int PublicHttpsPost(std::string_view endpoint, std::string_view path,
                    std::string_view token, std::string_view body,
                    std::string& response) {
  // The blocking control API is also used before the remoting event loop
  // starts. Run Chromium I/O on its own sequence, never nest the UI loop.
  int result = net::ERR_FAILED;
  std::thread io_thread([&] {
    base::SingleThreadTaskExecutor io(base::MessagePumpType::IO);
    auto context = base::MakeRefCounted<NetworkContext>(io.task_runner(), std::string());
    ControlReply reply;
    auto request = context->GetURLRequestContext()->CreateRequest(
        GURL("https://" + std::string(endpoint) + std::string(path)),
        net::DEFAULT_PRIORITY, &reply, kTraffic, net::handles::kInvalidNetworkHandle);
    request->set_method("POST");
    request->set_disallow_credentials();
    request->set_upload(net::ElementsUploadDataStream::CreateWithReader(
        net::UploadOwnedBytesElementReader::CreateWithString(std::string(body))));
    if (!token.empty())
      request->SetExtraRequestHeaderByName("Authorization", "Bearer " + std::string(token), true);
    base::OneShotTimer timeout;
    timeout.Start(FROM_HERE, base::Seconds(6), base::BindOnce(
        &ControlReply::Finish, base::Unretained(&reply), net::ERR_TIMED_OUT));
    request->Start();
    reply.loop.Run();
    result = reply.status;
    response = std::move(reply.body);
  });
  io_thread.join();
  return result;
}

}  // namespace remote_desktop
