#include "remote_desktop/host/host_platform.h"

#include <windows.h>
#include <commctrl.h>

#include "remote_desktop/host/win/host_dialog.h"
#include "remoting/host/chromoting_host_context.h"
#include "remoting/host/it2me/it2me_native_messaging_host.h"

namespace remote_desktop {
namespace {
class LocalHost final : public remoting::It2MeHost {
 public:
  void Connect(std::unique_ptr<remoting::ChromotingHostContext> context,
               base::Value::Dict policies,
               std::unique_ptr<remoting::It2MeConfirmationDialogFactory>,
               base::WeakPtr<Observer> observer,
               CreateDeferredConnectContext create,
               const std::string& username,
               const remoting::protocol::IceConfig& ice_config) override {
    It2MeHost::Connect(std::move(context), std::move(policies),
                       std::make_unique<remoting::HostConfirmationDialogFactory>(),
                       std::move(observer), std::move(create), username, ice_config);
  }
 protected:
  ~LocalHost() override = default;
};
class Factory final : public remoting::It2MeHostFactory {
 public:
  scoped_refptr<remoting::It2MeHost> CreateIt2MeHost() override {
    return base::MakeRefCounted<LocalHost>();
  }
  std::unique_ptr<remoting::It2MeHostFactory> Clone() const override {
    return std::make_unique<Factory>();
  }
};
}  // namespace

void InitializeHostPlatform() {
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
  InitCommonControlsEx(&controls);
}

std::unique_ptr<remoting::It2MeHostFactory> CreateHostFactory() {
  return std::make_unique<Factory>();
}

}  // namespace remote_desktop
