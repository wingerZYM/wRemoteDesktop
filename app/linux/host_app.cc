#include "remote_desktop/app/linux/host_app.h"

#include <gtk/gtk.h>

#include <string>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/linux/host_platform.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {

int RunLinuxHostSession() {
  WatchSessionLauncher();
  if (!OpenLinuxHostDisplay()) {
    Status("NO_DESKTOP");
    g_printerr("%s\n", std::string(l10n::Tr(l10n::Id::kLinuxDisplayRequired)).c_str());
    return 1;
  }
  if (!ClaimLinuxHostDisplay()) {
    Status("DISPLAY_BUSY");
    return 1;
  }
  if (StopRequested() || !InitializeSessionIcu())
    return 1;
  return RunHost();
}

}  // namespace remote_desktop
