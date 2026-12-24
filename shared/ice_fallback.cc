#include "remote_desktop/shared/ice_fallback.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

#include "third_party/webrtc/api/environment/environment_factory.h"
#include "third_party/webrtc/api/field_trials_view.h"
#include "third_party/webrtc/api/make_ref_counted.h"
#include "third_party/webrtc/p2p/base/default_ice_transport_factory.h"  // nogncheck
#include "third_party/webrtc/p2p/base/p2p_constants.h"

namespace remote_desktop {
namespace {

// A fast direct check can stop gathering before TURN/TCP finishes allocating.
// Finish this gathering round on both peers without enabling regathering.
class GatheringTrials final : public webrtc::FieldTrialsView {
 public:
  explicit GatheringTrials(const webrtc::Environment& env) : env_(env) {}

  std::string Lookup(std::string_view key) const override {
    auto value = env_.field_trials().Lookup(key);
    if (key == "WebRTC-IceFieldTrials" &&
        value.find("stop_gather_on_strongly_connected") == std::string::npos) {
      if (!value.empty()) {
        value += ",";
      }
      value += "stop_gather_on_strongly_connected:false";
    }
    return value;
  }

 private:
  const webrtc::Environment env_;
};

bool StreamRelay(const webrtc::Candidate& candidate) {
  if (!candidate.is_relay()) {
    return false;
  }
  const auto& protocol = candidate.relay_protocol();
  if (!protocol.empty()) {
    return protocol == "tcp" || protocol == "tls";
  }

  // SDP omits the remote first hop. Both desktop peers use WebRTC's TURN
  // type preference in the high byte. This is only a retention hint. ICE
  // still has to validate the pair and decides when to select it.
  const auto type = candidate.priority() >> 24;
  return type == webrtc::ICE_TYPE_PREFERENCE_RELAY_TCP ||
         type == webrtc::ICE_TYPE_PREFERENCE_RELAY_TLS;
}

class ControllerFactory final : public webrtc::IceControllerFactoryInterface {
 public:
  std::unique_ptr<webrtc::IceControllerInterface> Create(
      const webrtc::IceControllerFactoryArgs& args) override {
    return std::make_unique<DesktopIceController>(args);
  }
};

class TransportFactory final : public webrtc::IceTransportFactory {
 public:
  webrtc::scoped_refptr<webrtc::IceTransportInterface> CreateIceTransport(
      const std::string& name,
      int component,
      webrtc::IceTransportInit init) override {
    // Match DefaultIceTransportFactory except for the controller used during
    // synchronous channel construction.
    ControllerFactory factory;
    init.set_ice_controller_factory(&factory);
    return webrtc::make_ref_counted<webrtc::DefaultIceTransport>(
        webrtc::P2PTransportChannel::Create(name, component, std::move(init)));
  }
};

}  // namespace

DesktopIceController::DesktopIceController(
    const webrtc::IceControllerFactoryArgs& args)
    : BasicIceController(args), retired_(args.is_connection_pruned_func) {}

DesktopIceController::~DesktopIceController() = default;

std::vector<const webrtc::Connection*>
DesktopIceController::PruneConnections() {
  auto prune = BasicIceController::PruneConnections();
  if (prune.empty()) {
    return prune;
  }

  // On the same network a direct pair normally prunes all lower-priority
  // pairs, even before the first check. Protect at most one stream pair.
  // Use pair priority (shared by both agents), not local arrival order.
  const webrtc::Connection* backup = nullptr;
  for (const auto* c : GetConnections()) {
    if (!c->active() || c->pruned() || !StreamRelay(c->local_candidate()) ||
        !StreamRelay(c->remote_candidate()) || retired_(c)) {
      continue;
    }
    if (!backup || c->priority() > backup->priority()) {
      backup = c;
    }
  }
  if (backup) {
    std::erase(prune, backup);
  }
  return prune;
}

webrtc::Environment WithStreamRelayGathering(const webrtc::Environment& env) {
  webrtc::EnvironmentFactory factory(env);
  factory.Set(std::make_unique<GatheringTrials>(env));
  return factory.Create();
}

std::unique_ptr<webrtc::IceTransportFactory> MakeDesktopIceTransportFactory() {
  return std::make_unique<TransportFactory>();
}

}  // namespace remote_desktop
