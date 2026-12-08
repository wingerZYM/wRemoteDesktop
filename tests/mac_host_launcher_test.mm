#import <AppKit/AppKit.h>

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "base/check.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/mac/host_app.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/mac/host_platform.h"

namespace {

using remote_desktop::l10n::Id;
using remote_desktop::l10n::Tr;

bool desktop = false, screen = false, input = false;

bool WaitForGate(const char* path) {
  for (int i = 0; i < 600 && getppid() != 1; ++i) {
    if (access(path, F_OK) == 0)
      return true;
    usleep(100000);
  }
  return false;
}

NSButton* Button(NSWindow* window, Id id) {
  for (NSView* view in window.contentView.subviews) {
    if ([view isKindOfClass:NSButton.class] && [[(NSButton*)view title] isEqual:@(Tr(id))])
      return (NSButton*)view;
  }
  return nil;
}

bool Label(NSWindow* window, NSString* text) {
  for (NSView* view in window.contentView.subviews) {
    if ([view isKindOfClass:NSTextField.class] &&
        [[(NSTextField*)view stringValue] isEqual:text])
      return true;
  }
  return false;
}

void Click(NSWindow* window, Id id) {
  NSButton* button = Button(window, id);
  CHECK(button.enabled);
  CHECK([NSApp sendAction:button.action to:button.target from:button]);
}

void Exercise(const base::FilePath& directory) {
  __block int phase = 0;
  __block NSWindow* window = nil;
  const auto share = directory.AppendASCII("share");
  const auto end = directory.AppendASCII("end");
  CHECK(setenv("WRD_TEST_SHARE", share.value().c_str(), 1) == 0);
  CHECK(setenv("WRD_TEST_END", end.value().c_str(), 1) == 0);
  const bool expiry = std::getenv("WRD_TEST_EXPIRY") != nullptr;
  __block NSTimeInterval ready_time = 0;
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:expiry ? 345 : 90];
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:^(NSTimer* timer) {
    CHECK(deadline.timeIntervalSinceNow > 0) << "Host regression phase " << phase;
    switch (phase) {
      case 0:
        for (NSWindow* candidate in NSApp.windows) {
          if (Button(candidate, Id::kGenerateCode))
            window = candidate;
        }
        if (!window)
          return;
        CHECK(Label(window, @(Tr(Id::kMacUnlock))));
        CHECK(!Button(window, Id::kCopyCode).enabled);
        desktop = input = true;
        Click(window, Id::kGenerateCode);
        CHECK(Label(window, @(Tr(Id::kMacPermissionsNeeded))));
        CHECK(!Button(window, Id::kCheckPermissions).hidden);
        // AppKit attaches sheets only when the parent has a screen.
        if (window.screen) {
          Click(window, Id::kCheckPermissions);
          NSWindow* sheet = window.attachedSheet;
          CHECK(sheet);
          [window endSheet:sheet returnCode:NSAlertFirstButtonReturn];
        }
        screen = true;
        input = false;
        Click(window, Id::kGenerateCode);
        CHECK(Label(window, @(Tr(Id::kMacPermissionsNeeded))));
        CHECK(!Button(window, Id::kCheckPermissions).hidden);
        input = true;
        Click(window, Id::kGenerateCode);
        break;
      case 1:
        if (!Label(window, @"1111 1111 1111"))
          return;
        CHECK(Button(window, Id::kCopyCode).enabled);
        {
          NSButton* shortcut = Button(window, Id::kCheckPermissions);
          CHECK(shortcut && shortcut.hidden);
          NSPopUpButton* permissions = nil;
          for (NSView* view in window.contentView.subviews)
            if ([view isKindOfClass:NSPopUpButton.class])
              permissions = (NSPopUpButton*)view;
          CHECK(permissions && !permissions.hidden);
          NSMenuItem* check = [permissions itemWithTitle:@(Tr(Id::kCheckPermissions))];
          CHECK(check && check.target == shortcut.target && check.action == shortcut.action);
        }
        CHECK(base::WriteFile(share, "ready"));
        break;
      case 2:
        if (!Label(window, @(Tr(Id::kSharing))))
          return;
        CHECK(!Button(window, Id::kCopyCode).enabled);
        Click(window, Id::kStopAssistance);
        CHECK(!Button(window, Id::kStopAssistance).enabled);
        CHECK(Label(window, @(Tr(Id::kStoppingHost))));
        break;
      case 3:
        if (!Button(window, Id::kNewCode).enabled)
          return;
        CHECK(Label(window, @(Tr(Id::kHostEnded))));
        CHECK(setenv("WRD_TEST_CODE", "222222222222", 1) == 0);
        Click(window, Id::kNewCode);
        break;
      case 4:
        if (!Label(window, @"2222 2222 2222"))
          return;
        CHECK(base::WriteFile(end, "done"));
        break;
      case 5:
        if (!Button(window, Id::kNewCode).enabled)
          return;
        CHECK(Label(window, @(Tr(Id::kHostEnded))));
        CHECK(!Button(window, Id::kCopyCode).enabled);
        CHECK(setenv("WRD_TEST_CODE", "333333333333", 1) == 0);
        Click(window, Id::kNewCode);
        break;
      case 6:
        if (!Label(window, @"3333 3333 3333"))
          return;
        CHECK(Button(window, Id::kCopyCode).enabled);
        {
          NSButton* shortcut = Button(window, Id::kCheckPermissions);
          CHECK(shortcut && shortcut.hidden);
          NSPopUpButton* permissions = nil;
          for (NSView* view in window.contentView.subviews)
            if ([view isKindOfClass:NSPopUpButton.class])
              permissions = (NSPopUpButton*)view;
          CHECK(permissions && !permissions.hidden);
          NSMenuItem* check = [permissions itemWithTitle:@(Tr(Id::kCheckPermissions))];
          CHECK(check && check.target == shortcut.target && check.action == shortcut.action);
        }
        CHECK(Label(window, @(Tr(Id::kHostWaitingCode))));
        std::puts("PASS AppKit desktop and permission gates, code, stop, peer end and manual renewal");
        if (expiry) {
          ready_time = NSProcessInfo.processInfo.systemUptime;
          break;
        }
        [timer invalidate];
        [NSApp terminate:nil];
        return;
      case 7:
        if (!Button(window, Id::kNewCode).enabled)
          return;
        CHECK(NSProcessInfo.processInfo.systemUptime - ready_time >= 299);
        CHECK(Label(window, @(Tr(Id::kHostCodeExpired))));
        CHECK(!Button(window, Id::kCopyCode).enabled && !Label(window, @"3333 3333 3333"));
        CHECK(setenv("WRD_TEST_CODE", "444444444444", 1) == 0);
        Click(window, Id::kNewCode);
        break;
      case 8:
        if (!Label(window, @"4444 4444 4444"))
          return;
        std::puts("PASS unused code expired and the same AppKit window generated a fresh code");
        [timer invalidate];
        [NSApp terminate:nil];
        return;
    }
    ++phase;
  }];
}
}  // namespace

// Test-only implementations. This target links the launcher and its pipes;
// the session child only emits events and never captures or controls a desktop.
namespace remote_desktop {
bool HasMacGraphicSession() { return true; }
bool HasMacDesktop() { return desktop; }
bool HasScreenPermission() { return screen; }
bool HasInputPermission() { return input; }
bool LoadMacHostResources() { return true; }
void OpenMacHostPermissionSettings(MacHostPermission) { CHECK(false); }

int RunHost() {
  const std::string code = std::getenv("WRD_TEST_CODE");
  std::printf("READY %s\n", code.c_str());
  std::fflush(stdout);
  if (code == "222222222222")
    return WaitForGate(std::getenv("WRD_TEST_END")) ? 0 : 2;
  if (code == "111111111111") {
    if (!WaitForGate(std::getenv("WRD_TEST_SHARE")))
      return 2;
    std::puts("CONNECTING\nCONSENT_ACCEPTED\nCONNECTED");
    std::fflush(stdout);
  }
  while (std::getchar() != EOF) {}
  std::puts("HOST_ERROR");
  return 1;
}
}  // namespace remote_desktop

int main(int argc, char** argv) {
  @autoreleasepool {
    if ([NSProcessInfo.processInfo.arguments containsObject:@"--desktop-session"])
      return remote_desktop::RunMacHost(argc, argv);
    base::ScopedTempDir tmp;
    CHECK(tmp.CreateUniqueTempDir());
    CHECK(setenv("WRD_TEST_CODE", "111111111111", 1) == 0);
    Exercise(tmp.GetPath());
    return remote_desktop::RunMacHost(argc, argv);
  }
}
