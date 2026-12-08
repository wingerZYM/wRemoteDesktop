#include "remote_desktop/host/consent_sender.h"

#include "remoting/proto/ftl/v1/chromoting_message.pb.h"
#include "remoting/proto/ftl/v1/ftl_messages.pb.h"

namespace remote_desktop {
ConsentSender::ConsentSender(remoting::SignalStrategy* strategy,
                             remoting::SignalingAddress peer)
    : strategy_(strategy), peer_(std::move(peer)) {
  strategy_->AddListener(this);
}
ConsentSender::~ConsentSender() {
  strategy_->RemoveListener(this);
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
  strategy_->SendMessage(peer_, std::move(message));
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

bool ConsentSender::OnSignalStrategyIncomingStanza(const jingle_xmpp::XmlElement*) {
  return false;
}

bool ConsentSender::OnSignalStrategyIncomingMessage(
    const remoting::ftl::Id& sender,
    const std::string& registration,
    const remoting::ftl::ChromotingMessage& message) {
  return OnReceipt(remoting::SignalingAddress::CreateFtlSignalingAddress(
                       sender.id(), registration),
                   message);
}
}  // namespace remote_desktop
