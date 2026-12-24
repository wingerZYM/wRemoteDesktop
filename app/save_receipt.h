#pragma once

#include <string_view>

namespace remote_desktop {
// Only one transfer can be pending. Keep an earlier lost receipt visible
// even if the user completes another transfer before leaving the session.
class SaveReceipt {
 public:
  void Observe(std::string_view line) {
    if (line == "UPLOAD_WAITING_RECEIPT")
      pending_ = true;
    if (line == "UPLOAD_UNCONFIRMED")
      lost_ = true;
    if (line == "UPLOAD_SENT" || line == "UPLOAD_ERROR" ||
        line == "UPLOAD_CANCELED" || line == "UPLOAD_UNCONFIRMED")
      pending_ = false;
  }
  bool unconfirmed() const { return lost_ || pending_; }

 private:
  bool pending_ = false;
  bool lost_ = false;
};
}  // namespace remote_desktop
