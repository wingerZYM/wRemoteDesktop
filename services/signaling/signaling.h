#pragma once
#include <memory>
#include <vector>
#include "remote_desktop/shared/video_rate.h"
#include "remote_desktop/services/signaling/admission.h"
#include "remote_desktop/shared/tls.h"
namespace net { class IPEndPoint; }

namespace remote_desktop {
struct TurnConfig {
  TurnConfig();
  TurnConfig(TurnConfig&&);
  TurnConfig& operator=(TurnConfig&&);
  ~TurnConfig();

  std::vector<std::string> stun_urls;
  std::vector<std::string> relay_urls;
  std::string secret;
  bool relay_only = false;
  unsigned max_rate_kbps = kTurnMaxKbps;
};

class SignalingServer {
 public:
  struct State;
  static std::unique_ptr<SignalingServer> Start(SSL_CTX* tls, const net::IPEndPoint& endpoint, TurnConfig turn, AdmissionPolicy admission);
  ~SignalingServer();
  int port() const;

 private:
  explicit SignalingServer(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};
}  // namespace remote_desktop
