#include "remote_desktop/app/mac/viewer_app.h"

#import <AppKit/AppKit.h>

#include <cstdio>
#include <string>
#include <utility>

#import "remote_desktop/app/l10n/mac_language.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/viewer/viewer.h"

namespace remote_desktop {

int RunMacViewerSession(bool child, bool first_frame) {
  if (child) {
    WatchSessionLauncher();
  }
  if (StopRequested() || !InitializeSessionIcu()) {
    return 2;
  }
  std::string invitation;
  for (int c;
       invitation.size() <= 512 && (c = std::getchar()) != EOF && c != '\n';) {
    invitation.push_back(static_cast<char>(c));
  }
  if (invitation.size() > 512 || StopRequested()) {
    return 2;
  }
  if (!first_frame) {
    [NSApplication sharedApplication];
    l10n::InstallMacAppMenu(true);
  }
  return RunViewer(std::move(invitation));
}

}  // namespace remote_desktop
