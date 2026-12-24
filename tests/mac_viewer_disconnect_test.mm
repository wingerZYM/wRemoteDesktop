#import <AppKit/AppKit.h>

#include "testing/gtest/include/gtest/gtest.h"
#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "remote_desktop/app/mac/launcher.h"
#include "remote_desktop/tests/mac_launcher_controls.h"

// The test owns its AppKit window. Run one scenario per launch; the GUI can be
// exercised from SSH without sending input to another application.
#include "base/base_paths_mac.h"
#include "base/check.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace {

std::string ReadCode() {
  std::string code;
  for (int c = std::getchar(); c != EOF && c != '\n' && code.size() < 13;
       c = std::getchar()) {
    code.push_back(static_cast<char>(c));
  }
  return code;
}

int SimulateSession() {
  sigset_t stop;
  sigemptyset(&stop);
  sigaddset(&stop, SIGTERM);
  if (sigprocmask(SIG_BLOCK, &stop, nullptr) != 0) {
    return 2;
  }
  const auto invitation = ReadCode();
  if (invitation == "777777777777") {
    // Deliver late progress after the startup deadline. SIGTERM is blocked.
    sleep(62);
    std::puts("REQUESTING\nCONSENT_REQUIRED");
    std::fflush(stdout);
    sleep(25);  // Also lets the fixture exit if its test parent fails.
    return 2;
  }
  std::puts("REQUESTING\nCONSENT_REQUIRED");
  if (invitation == "222222222222") {
    std::puts("CONSENT_ACCEPTED");
  } else if (invitation == "333333333333") {
    std::puts("CONNECTED");
  } else if (invitation == "444444444444") {
    std::puts("CONNECTED\nFIRST_FRAME 640x480");
  } else if (invitation == "666666666666") {
    std::puts("CONNECTED\nFIRST_FRAME 1280x720");
  } else if (invitation == "999999999999") {
    // Replay a Host stop after the first frame, without a local disconnect.
    std::puts("CONSENT_ACCEPTED\nCONNECTED\nFIRST_FRAME 1280x720\n"
              "CONNECTION_FAILED");
    return 0;
  } else if (invitation == "555555555555") {
    std::puts("CONSENT_DECLINED");
    return 1;
  }
  std::fflush(stdout);
  int received;
  if (sigwait(&stop, &received) != 0) {
    return 2;
  }
  // Progress or failure arriving during shutdown must not change the result.
  std::puts("CONNECTED\nUNREACHABLE");
  return 1;
}

void Report(NSString* event, NSString* label, NSString* status) {
  NSString* line =
      [NSString stringWithFormat:@"%@ %@ / %@\n", event, label, status];
  [NSFileHandle.fileHandleWithStandardOutput
      writeData:[line dataUsingEncoding:NSUTF8StringEncoding]];
}

void Require(bool condition, NSString* message) {
  if (!condition) {
    NSLog(@"FAIL %@", message);
    std::exit(1);
  }
}

void Exercise(NSString* code,
              NSString* expected,
              bool connected,
              bool wait_for_exit,
              bool real,
              NSWindow* reconnect_window = nil) {
  __block NSTextField* field = nil;
  __block NSTextField* status = nil;
  __block NSButton* button = nil;
  __block bool started = false;
  __block bool stopping = false;
  const bool slow = !real && [code isEqual:@"777777777777"];
  __block NSTimeInterval start_time = 0;
  __block NSTimeInterval stop_started = 0;
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:(real || slow) ? 130 : 45];
  void (^tick)(NSTimer*) = ^(NSTimer* timer) {
    Require(deadline.timeIntervalSinceNow > 0,
            [NSString stringWithFormat:@"timeout: %@ / %@", button.title,
                                       status.stringValue]);
    if (!started) {
      NSWindow* window = NSApp.keyWindow ?: NSApp.windows.firstObject;
      if (!window) {
        return;
      }
      for (NSView* view in VisibleControls(window.contentView)) {
        if ([view isKindOfClass:NSButton.class]) {
          button = (NSButton*)view;
        }
        if ([view isKindOfClass:NSTextField.class]) {
          NSTextField* text = (NSTextField*)view;
          if (text.editable) {
            field = text;
          } else if ([text.identifier isEqual:@"viewer-status"]) {
            status = text;
          }
        }
      }
      Require(field && status && [button.title isEqual:@(Tr(Id::kConnect))],
              @"launcher controls");
      Require(!reconnect_window || field.window == reconnect_window, @"same launcher window");
      field.stringValue = @"short";
      [field.delegate controlTextDidChange:
          [NSNotification notificationWithName:NSControlTextDidChangeNotification object:field]];
      Require(!button.enabled && [status.stringValue isEqual:@(Tr(Id::kInvalidTwelveDigits))],
              @"invalid input is rejected while typing");
      field.stringValue = code;
      // Programmatic edits do not generate the delegate callback.
      [field.delegate
          controlTextDidChange:
              [NSNotification
                  notificationWithName:NSControlTextDidChangeNotification
                                object:field]];
      Require(button.enabled, @"valid invitation");
      // AppKit can give a rounded field a small editor even in a tall frame.
      // The full line of large digits must fit while the invitation is edited.
      CGFloat line = field.font.ascender - field.font.descender;
      Require(NSHeight([field.cell drawingRectForBounds:field.bounds]) >= line,
              @"assistance code would be clipped");
      if (NSText* editor = field.currentEditor)
        Require(NSHeight(editor.visibleRect) >= line, @"editing clips the assistance code");
      // performClick: animates the button and can deliver the child's
      // CONNECTED event before it returns. Observe the initial state on this
      // same UI turn, before allowing queued session events to run.
      Require([NSApp sendAction:button.action to:button.target from:button], @"start action");
      Require([button.title isEqual:@(Tr(Id::kCancelConnection))] && button.enabled &&
                  !field.enabled,
              [NSString stringWithFormat:@"initial cancel action: %@, button %d, field %d, status %@", button.title, button.enabled, field.enabled, status.stringValue]);
      start_time = NSProcessInfo.processInfo.systemUptime;
      started = true;
      return;
    }
    if (slow && !stop_started && [status.stringValue isEqual:@(Tr(Id::kDisconnecting))]) {
      stop_started = NSProcessInfo.processInfo.systemUptime;
      Require(stop_started - start_time >= 59, @"early startup timeout");
    }
    if (slow) {
      Require(![status.stringValue isEqual:@(Tr(Id::kAwaitingConsent))],
              @"accepted progress after the startup deadline");
    }
    if (!stopping && !wait_for_exit) {
      bool frame = [expected isEqual:@"FIRST_FRAME"];
      if (frame ? ![status.stringValue hasPrefix:@(loc::Message(Id::kFirstFrame).Render().c_str())]
                : ![status.stringValue isEqual:expected]) {
        return;
      }
      if (frame && !real) {
        NSString* size = reconnect_window ? @"1280x720" : @"640x480";
        Require([status.stringValue containsString:size], @"frame belongs to this invitation");
      }
      if (const char* gate = std::getenv("WRD_TEST_STOP_GATE")) {
        if (access(gate, F_OK) != 0) {
          return;
        }
      }
      NSString* action = connected ? @(Tr(Id::kDisconnect)) : @(Tr(Id::kCancelConnection));
      Require(button.enabled && [button.title isEqual:action],
              @"wrong active action");
      Report(@"ACTION", action, status.stringValue);
      stop_started = NSProcessInfo.processInfo.systemUptime;
      [button performClick:nil];
      Require(!button.enabled || (field.enabled && [button.title isEqual:@(Tr(Id::kConnect))]),
              @"stop action still enabled");
      stopping = true;
      return;
    }
    if (!field.enabled || ![button.title isEqual:@(Tr(Id::kConnect))]) {
      return;
    }
    NSString* result =
        wait_for_exit ? expected
                      : (connected ? @(Tr(Id::kDisconnected)) : @(Tr(Id::kCanceled)));
    Require(button.enabled == !connected && [status.stringValue isEqual:result],
            [NSString stringWithFormat:@"expected %@, got %@ (button enabled %d)",
                                       result, status.stringValue, button.enabled]);
    if (slow) {
      const auto elapsed = NSProcessInfo.processInfo.systemUptime - stop_started;
      Require(stop_started > 0 && elapsed >= 7.8 && elapsed < 20, @"expected the 8-second SIGKILL timer");
      Report(@"STOP", @"SIGKILL", [NSString stringWithFormat:@"%.1f s", elapsed]);
    }
    [timer invalidate];
    Report(@"PASS", expected, result);
    Require([field.stringValue isEqual:(connected ? @"" : code)], @"invitation after the session");
    if (!real && [expected isEqual:@"FIRST_FRAME"]) {
      if (!reconnect_window) {
        Exercise(@"666666666666", expected, true, false, false, field.window);
      } else {
        Exercise(@"999999999999", @(Tr(Id::kSessionEnded)), true, true, false,
                 field.window);
      }
      return;
    }
    [NSApp terminate:nil];
  };
  [NSTimer scheduledTimerWithTimeInterval:0.03 repeats:YES block:tick];
}

}  // namespace

void CheckMacFixture();

TEST(MacDesktopTest, ViewerDisconnect) {
  CheckMacFixture();
}

int RunMacFixture(int argc, char** argv) {
  @autoreleasepool {
    if ([NSProcessInfo.processInfo.arguments
            containsObject:@"--desktop-session"]) {
      CHECK([NSProcessInfo.processInfo.arguments containsObject:@"--role=viewer"]);
      // In a live test, the release executable receives the launcher's
      // original pipes, arguments and SIGTERM through the same process ID.
      if (char* release = std::getenv("WRD_TEST_VIEWER_EXECUTABLE")) {
        argv[0] = release;
        execv(release, argv);
        return 2;
      }
      return SimulateSession();
    }
    base::ScopedTempDir profile;
    if (const char* language = std::getenv("WRD_TEST_UI_LANGUAGE")) {
      CHECK(profile.CreateUniqueTempDir());
      CHECK(base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
      CHECK(loc::SetLanguage(std::string_view(language) == "en" ? loc::Language::kEnglish :
                             loc::Language::kChinese));
    }
    NSString* scenario =
        NSProcessInfo.processInfo.environment[@"WRD_TEST_SCENARIO"];
    NSDictionary* cases = @{
      @"waiting" : @[ @"111111111111", @(Tr(Id::kAwaitingConsent)) ],
      @"accepted" : @[ @"222222222222", @(Tr(Id::kConsentAccepted)) ],
      @"connected" : @[ @"333333333333", @(Tr(Id::kAwaitingFrame)) ],
      @"frame" : @[ @"444444444444", @"FIRST_FRAME" ],
      @"slow" : @[ @"777777777777", @(Tr(Id::kConnectFailed)) ],
      @"missing-config" : @[ @"888888888888", @(Tr(Id::kMissingConfig)) ],
      @"declined" : @[ @"555555555555", @(Tr(Id::kRemoteDeclined)) ],
    };
    NSArray* spec = scenario ? cases[scenario] : nil;
    Require(spec != nil, @"unknown scenario");
    const bool real = std::getenv("WRD_TEST_VIEWER_EXECUTABLE") != nullptr;
    Require(![scenario isEqual:@"missing-config"] || real, @"use the release child and a missing config");
    Require(![scenario isEqual:@"slow"] || !real, @"slow is a fixture scenario");
    NSString* code = spec[0];
    if (real) {
      const auto input = ReadCode();
      Require(input.size() == 12, @"missing invitation");
      code = @(input.c_str());
    }
    Exercise(code, spec[1],
             [scenario isEqual:@"connected"] || [scenario isEqual:@"frame"],
             [scenario isEqual:@"slow"] || [scenario isEqual:@"declined"] || [scenario isEqual:@"missing-config"], real);
    return remote_desktop::RunMacDesktop(argc, argv, remote_desktop::MacRole::kViewer);
  }
}
