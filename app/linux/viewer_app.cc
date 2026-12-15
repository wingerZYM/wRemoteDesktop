#include "remote_desktop/app/linux/viewer_app.h"

#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <cstdio>
#include <string>
#include <utility>

#include "base/linux_util.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/viewer/viewer.h"

namespace remote_desktop {

int RunLinuxViewerSession(bool child) {
  if (child) {
    const pid_t parent = getppid();
    if (parent == 1 || prctl(PR_SET_PDEATHSIG, SIGTERM) < 0 ||
        getppid() != parent)
      return 2;
  }
  logging::LoggingSettings logs;
  logs.logging_dest = logging::LOG_NONE;
  logging::InitLogging(logs);
  base::GetLinuxDistro();
  if (!InitializeSessionIcu())
    return 2;
  std::string invitation;
  for (int c;
       invitation.size() <= 512 && (c = std::getchar()) != EOF && c != '\n';)
    invitation.push_back(static_cast<char>(c));
  return RunViewer(std::move(invitation));
}

}  // namespace remote_desktop
