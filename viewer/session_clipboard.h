#pragma once

#include <memory>
#include <string_view>

#include "base/memory/raw_ref.h"
#include "remote_desktop/viewer/text_clipboard.h"
#include "remoting/client/common/client_status_observer.h"
#include "remoting/protocol/clipboard_stub.h"

namespace remoting {
class RemotingClient;
}

namespace remote_desktop {

class SessionClipboard final : public remoting::ClientStatusObserver,
                               public remoting::protocol::ClipboardStub {
 public:
  explicit SessionClipboard(remoting::RemotingClient& client);
  ~SessionClipboard() override;

  void OnConnected() override;
  void OnDisconnected() override;
  void OnConnectionFailed() override;
  void InjectClipboardEvent(const remoting::protocol::ClipboardEvent& event) override;

 private:
  void OnCopy(std::string_view text);
  const raw_ref<remoting::RemotingClient> client_;
  std::unique_ptr<TextClipboard> clipboard_;
};

}  // namespace remote_desktop
