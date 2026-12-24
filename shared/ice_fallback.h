#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "third_party/webrtc/api/environment/environment.h"
#include "third_party/webrtc/api/ice_transport_interface.h"
#include "third_party/webrtc/p2p/base/basic_ice_controller.h"  // nogncheck

namespace remote_desktop {

class DesktopIceController final : public webrtc::BasicIceController {
 public:
  explicit DesktopIceController(const webrtc::IceControllerFactoryArgs& args);
  ~DesktopIceController() override;
  std::vector<const webrtc::Connection*> PruneConnections() override;

 private:
  const std::function<bool(const webrtc::Connection*)> retired_;
};

webrtc::Environment WithStreamRelayGathering(const webrtc::Environment& env);
std::unique_ptr<webrtc::IceTransportFactory> MakeDesktopIceTransportFactory();

}  // namespace remote_desktop
