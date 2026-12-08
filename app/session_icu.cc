#include "remote_desktop/app/session_icu.h"

#include "base/i18n/icu_util.h"

namespace remote_desktop {

bool InitializeSessionIcu() {
  return base::i18n::InitializeICU();
}

}  // namespace remote_desktop
