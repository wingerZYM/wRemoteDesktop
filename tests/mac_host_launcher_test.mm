#import <AppKit/AppKit.h>

#include "testing/gtest/include/gtest/gtest.h"
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "base/base_paths_mac.h"
#include "base/check.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/mac/launcher.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/mac/host_platform.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/tests/mac_launcher_controls.h"
#include "remote_desktop/viewer/viewer.h"

namespace {

using remote_desktop::l10n::Id;
using remote_desktop::l10n::Tr;

namespace loc = remote_desktop::l10n;
int permission_queries = 0;
bool desktop = false, screen = false, input = false;

bool WaitForGate(const char* path) {
  for (int i = 0; i < 600 && getppid() != 1; ++i) {
    if (access(path, F_OK) == 0) {
      return true;
    }
    usleep(100000);
  }
  return false;
}

NSButton* Button(NSWindow* window, Id id) {
  for (NSView* view in VisibleControls(window.contentView)) {
    if ([view isKindOfClass:NSButton.class] &&
        [[(NSButton*)view title] isEqual:@(Tr(id))]) {
      return (NSButton*)view;
    }
  }
  return nil;
}

bool Label(NSWindow* window, NSString* text) {
  for (NSView* view in VisibleControls(window.contentView)) {
    if ([view isKindOfClass:NSTextField.class] &&
        [[(NSTextField*)view stringValue] isEqual:text]) {
      return true;
    }
  }
  return false;
}

void Click(NSWindow* window, Id id) {
  NSButton* button = Button(window, id);
  CHECK(button.enabled);
  CHECK([NSApp sendAction:button.action to:button.target from:button]);
}

NSTextField* Entry(NSWindow* window) {
  for (NSView* view in VisibleControls(window.contentView)) {
    if ([view isKindOfClass:NSTextField.class] &&
        ((NSTextField*)view).editable) {
      return (NSTextField*)view;
    }
  }
  return nil;
}

// Render only the simulated launcher's own views. This needs no screen
// recording access and never reads pixels from another window.
void RenderFixture(NSWindow* window, NSString* name) {
  const char* path = std::getenv("WRD_TEST_SNAPSHOT_DIR");
  if (!path) {
    return;
  }
  NSView* view = window.contentView.superview ?: window.contentView;
  [view layoutSubtreeIfNeeded];
  NSRect rect = view.bounds;
  NSBitmapImageRep* bitmap = [view bitmapImageRepForCachingDisplayInRect:rect];
  CHECK(bitmap);
  [view cacheDisplayInRect:rect toBitmapImageRep:bitmap];
  NSData* data = [bitmap representationUsingType:NSBitmapImageFileTypePNG
                                      properties:@{}];
  CHECK([data writeToFile:[@(path) stringByAppendingPathComponent:name]
               atomically:YES]);
}

void ExerciseHome() {
  __block int phase = 0;
  __block NSWindow* window = nil;
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:50];
  void (^tick)(NSTimer*) = ^(NSTimer* timer) {
    CHECK(deadline.timeIntervalSinceNow > 0)
        << "Unified launcher phase " << phase;
    if (!window) {
      for (NSWindow* candidate in NSApp.windows) {
        if ([candidate.title isEqual:@"wRemoteDesktop"]) {
          window = candidate;
        }
      }
      if (!window) {
        return;
      }
    }
    switch (phase) {
      case 0: {
        CHECK(!permission_queries);
        CHECK(Button(window, Id::kGenerateCode).enabled);
        CHECK(Button(window, Id::kConnectPeer) &&
              !Button(window, Id::kConnectPeer).enabled);
        CHECK(!Button(window, Id::kCopyCode));
        RenderFixture(window, @"home.png");
        Click(window, Id::kGenerateCode);
        CHECK(Label(window, @(Tr(Id::kMacUnlock))));
        CHECK(!Button(window, Id::kConnectPeer));
        CHECK(Label(window, @(Tr(Id::kGetHelp))));
        CHECK(!Label(window, @(Tr(Id::kGivePeerCode))));
        CHECK(!Button(window, Id::kCopyCode));
        RenderFixture(window, @"locked.png");
        Click(window, Id::kReturnHome);
        desktop = screen = input = true;
        auto* field = Entry(window);
        CHECK(field && field.enabled);
        field.stringValue = @"123456789012";
        [field.delegate
            controlTextDidChange:
                [NSNotification
                    notificationWithName:NSControlTextDidChangeNotification
                                  object:field]];
        Click(window, Id::kConnectPeer);
        CHECK(!Button(window, Id::kGenerateCode));
        break;
      }
      case 1:
        if (!Label(
                window,
                @(loc::Message(Id::kFirstFrame, "640x480").Render().c_str()))) {
          return;
        }
        CHECK(!permission_queries);
        CHECK(Button(window, Id::kDisconnect).enabled);
        RenderFixture(window, @"viewer.png");
        Click(window, Id::kDisconnect);
        break;
      case 2:
        if (!Button(window, Id::kGenerateCode)) {
          return;
        }
        CHECK(Label(window, @(Tr(Id::kDisconnected))));
        CHECK(Entry(window).stringValue.length == 0);
        Click(window, Id::kGenerateCode);
        break;
      case 3:
        if (!Label(window, @"1111 1111 1111")) {
          return;
        }
        CHECK(permission_queries >= 2);
        CHECK(Label(window, @(Tr(Id::kGivePeerCode))));
        CHECK(Button(window, Id::kCopyCode).enabled);
        RenderFixture(window, @"host.png");
        CHECK(setenv("WRD_TEST_CODE", "333333333333", 1) == 0);
        Click(window, Id::kReplaceCode);
        CHECK(!Button(window, Id::kCopyCode).enabled);
        break;
      case 4:
        if (!Label(window, @"3333 3333 3333")) {
          return;
        }
        Click(window, Id::kStopAssistance);
        break;
      case 5:
        if (!Button(window, Id::kGenerateCode)) {
          return;
        }
        CHECK(!Button(window, Id::kCopyCode));
        CHECK(Entry(window).enabled);
        CHECK(Label(window, @(Tr(Id::kHostEnded))));
        std::puts("PASS unified AppKit home, permission "
                  "isolation, role changes, private "
                  "invitation, renewal and stop");
        [timer invalidate];
        [NSApp terminate:nil];
        return;
    }
    ++phase;
  };
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:tick];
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
  void (^tick)(NSTimer*) = ^(NSTimer* timer) {
    CHECK(deadline.timeIntervalSinceNow > 0)
        << "Host regression phase " << phase;
    switch (phase) {
      case 0:
        for (NSWindow* candidate in NSApp.windows) {
          if (Button(candidate, Id::kGenerateCode)) {
            window = candidate;
          }
        }
        if (!window) {
          return;
        }
        CHECK(Label(window, @(Tr(Id::kMacUnlock))));
        CHECK(!Button(window, Id::kCopyCode).enabled);
        desktop = input = true;
        Click(window, Id::kGenerateCode);
        CHECK(Label(window, @(Tr(Id::kMacPermissionsNeeded))));
        CHECK(!Button(window, Id::kCheckPermissions).hidden);
        // AppKit attaches sheets only when the
        // parent has a screen.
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
        if (!Label(window, @"1111 1111 1111")) {
          return;
        }
        CHECK(Button(window, Id::kCopyCode).enabled);
        CHECK(Button(window, Id::kCheckPermissions).enabled);
        CHECK(base::WriteFile(share, "ready"));
        break;
      case 2:
        if (!Label(window, @(Tr(Id::kSharing)))) {
          return;
        }
        CHECK(!Button(window, Id::kCopyCode).enabled);
        Click(window, Id::kStopAssistance);
        CHECK(!Button(window, Id::kStopAssistance).enabled);
        CHECK(Label(window, @(Tr(Id::kStoppingHost))));
        break;
      case 3:
        if (!Button(window, Id::kNewCode).enabled) {
          return;
        }
        CHECK(Label(window, @(Tr(Id::kHostEnded))));
        CHECK(setenv("WRD_TEST_CODE", "222222222222", 1) == 0);
        Click(window, Id::kNewCode);
        break;
      case 4:
        if (!Label(window, @"2222 2222 2222")) {
          return;
        }
        CHECK(base::WriteFile(end, "done"));
        break;
      case 5:
        if (!Button(window, Id::kNewCode).enabled) {
          return;
        }
        CHECK(Label(window, @(Tr(Id::kHostEnded))));
        CHECK(!Button(window, Id::kCopyCode).enabled);
        CHECK(setenv("WRD_TEST_CODE", "333333333333", 1) == 0);
        Click(window, Id::kNewCode);
        break;
      case 6:
        if (!Label(window, @"3333 3333 3333")) {
          return;
        }
        CHECK(Button(window, Id::kCopyCode).enabled);
        CHECK(Button(window, Id::kCheckPermissions).enabled);
        CHECK(Label(window, @(Tr(Id::kHostWaitingCode))));
        std::puts("PASS AppKit desktop and "
                  "permission gates, code, stop, "
                  "peer end and manual renewal");
        if (expiry) {
          ready_time = NSProcessInfo.processInfo.systemUptime;
          break;
        }
        [timer invalidate];
        [NSApp terminate:nil];
        return;
      case 7:
        if (!Button(window, Id::kNewCode).enabled) {
          return;
        }
        CHECK(NSProcessInfo.processInfo.systemUptime - ready_time >= 299);
        CHECK(Label(window, @(Tr(Id::kHostCodeExpired))));
        CHECK(!Label(window, @(Tr(Id::kGivePeerCode))));
        CHECK(!Button(window, Id::kCopyCode));
        CHECK(!Label(window, @"3333 3333 3333"));
        CHECK(setenv("WRD_TEST_CODE", "444444444444", 1) == 0);
        Click(window, Id::kNewCode);
        break;
      case 8:
        if (!Label(window, @"4444 4444 4444")) {
          return;
        }
        std::puts("PASS unused code expired and "
                  "the same AppKit window "
                  "generated a fresh code");
        [timer invalidate];
        [NSApp terminate:nil];
        return;
    }
    ++phase;
  };
  [NSTimer scheduledTimerWithTimeInterval:0.05 repeats:YES block:tick];
}
}  // namespace

// Test-only implementations. This target links the launcher and its pipes;
// the session child only emits events and never captures or controls a desktop.
namespace remote_desktop {
bool HasMacGraphicSession() {
  return true;
}
bool HasMacDesktop() {
  return desktop;
}
bool HasScreenPermission() {
  ++permission_queries;
  return screen;
}
bool HasInputPermission() {
  ++permission_queries;
  return input;
}
bool LoadMacHostResources() {
  return true;
}
void OpenMacHostPermissionSettings(MacHostPermission) {
  CHECK(false);
}

int RunViewer(std::string invitation) {
  NSArray* args = NSProcessInfo.processInfo.arguments;
  CHECK([args containsObject:@"--role=viewer"]);
  CHECK(![args containsObject:@"123456789012"]);
  CHECK(invitation == "123456789012");
  std::puts("CONNECTED\nFIRST_FRAME 640x480");
  std::fflush(stdout);
  while (!StopRequested()) {
    usleep(10000);
  }
  return 0;
}

int RunHost() {
  CHECK([NSProcessInfo.processInfo.arguments containsObject:@"--role=host"]);
  const std::string code = std::getenv("WRD_TEST_CODE");
  std::printf("READY %s\n", code.c_str());
  std::fflush(stdout);
  if (code == "222222222222") {
    return WaitForGate(std::getenv("WRD_TEST_END")) ? 0 : 2;
  }
  if (code == "111111111111" && !std::getenv("WRD_TEST_UNIFIED")) {
    if (!WaitForGate(std::getenv("WRD_TEST_SHARE"))) {
      return 2;
    }
    std::puts("CONNECTING\nCONSENT_ACCEPTED\nCONNECTED");
    std::fflush(stdout);
  }
  while (std::getchar() != EOF) {
  }
  std::puts("HOST_ERROR");
  return 1;
}
}  // namespace remote_desktop

void CheckMacFixture();

TEST(MacDesktopTest, HostLauncher) {
  CheckMacFixture();
}

int RunMacFixture(int argc, char** argv) {
  @autoreleasepool {
    if ([NSProcessInfo.processInfo.arguments
            containsObject:@"--desktop-session"]) {
      return remote_desktop::RunMacDesktop(argc, argv,
                                           remote_desktop::MacRole::kHost);
    }
    base::ScopedTempDir tmp;
    CHECK(tmp.CreateUniqueTempDir());
    if (const char* language = std::getenv("WRD_TEST_UI_LANGUAGE")) {
      CHECK(base::PathService::Override(base::DIR_APP_DATA, tmp.GetPath()));
      CHECK(loc::SetLanguage(std::string_view(language) == "en"
                                 ? loc::Language::kEnglish
                                 : loc::Language::kChinese));
    }
    CHECK(setenv("WRD_TEST_CODE", "111111111111", 1) == 0);
    if (std::getenv("WRD_TEST_UNIFIED")) {
      ExerciseHome();
      return remote_desktop::RunMacDesktop(argc, argv);
    }
    Exercise(tmp.GetPath());
    return remote_desktop::RunMacDesktop(argc, argv,
                                         remote_desktop::MacRole::kHost);
  }
}
