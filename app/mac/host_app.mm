#import "remote_desktop/app/mac/host_app.h"

#import <AppKit/AppKit.h>

#include <cstdio>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/mac/host_platform.h"
#include "remote_desktop/shared/runtime.h"

namespace remote_desktop {

int RunMacHostSession() {
  WatchSessionLauncher();
  if (StopRequested() || !InitializeSessionIcu() || !LoadMacHostResources()) {
    Status("HOST_ERROR");
    return 1;
  }
  return RunHost();
}

int PrintMacPermissions() {
  std::printf("desktop=%d screen_recording=%d accessibility=%d\n",
              HasMacDesktop(), HasScreenPermission(), HasInputPermission());
  return 0;
}

void ShowMacPermissions(NSWindow* window, void (^recheck)()) {
  using l10n::Id;
  using l10n::Tr;
  const bool desktop = HasMacDesktop();
  const bool screen = HasScreenPermission();
  const bool input = HasInputPermission();
  const Id next = !desktop          ? Id::kMacPermissionUnlock
                  : screen && input ? Id::kMacPermissionsReady
                                    : Id::kMacPermissionSettings;
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = @(Tr(Id::kPermissionsTitle));
  alert.informativeText = [NSString
      stringWithFormat:@(Tr(Id::kPermissionDetails)), NSUserName(),
                       @(Tr(desktop ? Id::kAvailable : Id::kUnavailable)),
                       @(Tr(screen ? Id::kGranted : Id::kNotGranted)),
                       @(Tr(input ? Id::kGranted : Id::kNotGranted)),
                       @(Tr(next))];
  [alert addButtonWithTitle:@(Tr(Id::kDone))];
  [alert addButtonWithTitle:@(Tr(Id::kScreenSettings))];
  [alert addButtonWithTitle:@(Tr(Id::kAccessibilitySettings))];
  [alert beginSheetModalForWindow:window
                completionHandler:^(NSModalResponse response) {
                  if (response == NSAlertSecondButtonReturn) {
                    OpenMacHostPermissionSettings(
                        MacHostPermission::kScreenRecording);
                  } else if (response == NSAlertThirdButtonReturn) {
                    OpenMacHostPermissionSettings(
                        MacHostPermission::kAccessibility);
                  } else if (response == NSAlertFirstButtonReturn) {
                    recheck();
                  }
                }];
}

}  // namespace remote_desktop
