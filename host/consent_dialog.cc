#include "remote_desktop/host/consent_dialog.h"

namespace remote_desktop {
ConsentDialog::ConsentDialog(WaitForConsentReceipt wait) : wait_(std::move(wait)) {}
ConsentDialog::~ConsentDialog() = default;

void ConsentDialog::ReturnResult(ResultCallback callback, Result result) {
  if (result == Result::OK || !wait_) {
    std::move(callback).Run(result);
    return;
  }
  wait_.Run(base::BindPostTaskToCurrentDefault(base::BindOnce(
      &ConsentDialog::Reject, weak_.GetWeakPtr(), std::move(callback))));
}

void ConsentDialog::Reject(ResultCallback callback) {
  std::move(callback).Run(Result::CANCEL);
}
}  // namespace remote_desktop
