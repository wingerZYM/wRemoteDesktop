#pragma once
#include "remoting/host/it2me/it2me_confirmation_dialog.h"
namespace remoting {
class HostConfirmationDialogFactory final : public It2MeConfirmationDialogFactory {
 public:
  HostConfirmationDialogFactory()
      : It2MeConfirmationDialogFactory(
            It2MeConfirmationDialog::DialogStyle::kConsumer) {}
  std::unique_ptr<It2MeConfirmationDialog> Create() override;
};
}  // namespace remoting
