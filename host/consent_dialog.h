#pragma once

#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/task/bind_post_task.h"
#include "remote_desktop/shared/consent_status.h"
#include "remoting/host/it2me/it2me_confirmation_dialog.h"

namespace remote_desktop {
using ReportConsent = base::RepeatingCallback<void(ConsentStatus)>;
using WaitForConsentReceipt = base::RepeatingCallback<void(base::OnceClosure)>;

// The client closes the connection after receiving a failure. Keep the native
// rejection pending until delivery (or a short timeout for older clients).
// While pending, the authenticator still withholds desktop and input access.
class ConsentDialog : public remoting::It2MeConfirmationDialog {
 public:
  explicit ConsentDialog(WaitForConsentReceipt wait);
  ~ConsentDialog() override;

 protected:
  void ReturnResult(ResultCallback callback, Result result);

 private:
  void Reject(ResultCallback callback);
  WaitForConsentReceipt wait_;
  base::WeakPtrFactory<ConsentDialog> weak_{this};
};

std::unique_ptr<remoting::It2MeConfirmationDialog> CreateConsentDialog(
    ReportConsent report,
    WaitForConsentReceipt wait);
}  // namespace remote_desktop
