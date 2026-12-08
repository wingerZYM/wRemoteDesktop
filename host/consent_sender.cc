#include "remote_desktop/host/consent_sender.h"

#include "remoting/proto/ftl/v1/chromoting_message.pb.h"

namespace remote_desktop {
ConsentSender::ConsentSender(remoting::FtlSignalStrategy* strategy,
                             remoting::SignalingAddress peer)
    : strategy_(strategy), peer_(std::move(peer)) {
  strategy_->AddFtlListener(this);
}
ConsentSender::~ConsentSender() {
  strategy_->RemoveFtlListener(this);
}

std::unique_ptr<remoting::It2MeConfirmationDialog>
ConsentSender::MakePlatformDialog() {
  return CreateConsentDialog(
      base::BindPostTaskToCurrentDefault(
          base::BindRepeating(&ConsentSender::Report, weak_.GetWeakPtr())),
      base::BindPostTaskToCurrentDefault(base::BindRepeating(
          &ConsentSender::WaitForReceipt, weak_.GetWeakPtr())));
}

void ConsentSender::Report(ConsentStatus status) {
  if (terminal_sent_) {
    return;
  }
  terminal_sent_ =
      status != ConsentStatus::kWaiting && status != ConsentStatus::kAccepted;
  remoting::ftl::ChromotingMessage message;
  message.mutable_xmpp()->set_stanza(ConsentStanza(status));
  strategy_->SendFtlMessage(peer_, std::move(message));
}

void ConsentSender::WaitForReceipt(base::OnceClosure finish) {
  if (acknowledged_) {
    std::move(finish).Run();
    return;
  }
  deadline_.Start(FROM_HERE, base::Seconds(4), std::move(finish));
}

bool ConsentSender::OnReceipt(const remoting::SignalingAddress& from,
                              const remoting::ftl::ChromotingMessage& message) {
  if (from != peer_ || !message.has_xmpp() ||
      message.xmpp().stanza() != kConsentReceipt) {
    return false;
  }
  if (terminal_sent_) {
    acknowledged_ = true;
    if (deadline_.IsRunning()) {
      deadline_.FireNow();
    }
  }
  return true;
}

bool ConsentSender::OnIncomingFtlMessage(
    const remoting::SignalingAddress& from,
    const remoting::ftl::ChromotingMessage& message) {
  return OnReceipt(from, message);
}
}  // namespace remote_desktop
