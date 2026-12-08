#pragma once

#include "base/memory/raw_ptr.h"
#include "base/timer/timer.h"
#include "remote_desktop/host/consent_dialog.h"
#include "remoting/signaling/ftl_signal_strategy.h"
#include "remoting/signaling/signaling_address.h"

namespace remote_desktop {
// Lives on the Host network sequence. Owned by the confirmation proxy's result
// callback, which is released before It2Me tears down the FTL strategy.
class ConsentSender final : public remoting::FtlSignalStrategy::FtlListener {
 public:
  ConsentSender(remoting::FtlSignalStrategy* strategy,
                remoting::SignalingAddress peer);
  ~ConsentSender() override;
  std::unique_ptr<remoting::It2MeConfirmationDialog> MakePlatformDialog();

 private:
  void Report(ConsentStatus status);
  void WaitForReceipt(base::OnceClosure finish);
  bool OnReceipt(const remoting::SignalingAddress& from,
                 const remoting::ftl::ChromotingMessage& message);
  bool OnIncomingFtlMessage(
      const remoting::SignalingAddress& from,
      const remoting::ftl::ChromotingMessage& message) override;
  const raw_ptr<remoting::FtlSignalStrategy> strategy_;
  const remoting::SignalingAddress peer_;
  bool terminal_sent_ = false;
  bool acknowledged_ = false;
  base::OneShotTimer deadline_;
  base::WeakPtrFactory<ConsentSender> weak_{this};
};
}  // namespace remote_desktop
