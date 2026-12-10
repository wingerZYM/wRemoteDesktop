#include "remote_desktop/shared/diagnostics.h"
#import <AppKit/AppKit.h>

#import "remote_desktop/app/mac/launcher_window.h"

#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <string>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/strings/sys_string_conversions.h"
#include "remote_desktop/app/mac/viewer_app.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/shared/runtime.h"
#include "remote_desktop/viewer/viewer.h"

#include "remote_desktop/app/l10n/language.h"
#import "remote_desktop/app/l10n/mac_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

@interface WRDViewerLauncher
    : NSObject <NSWindowDelegate, NSTextFieldDelegate, NSApplicationDelegate>
- (void)open;
@end

@implementation WRDViewerLauncher {
  WRDLauncherWindow* _window;
  NSTextField* _heading;
  NSTextField* _code;
  NSTextField* _status;
  NSButton* _connect;
  NSTask* _child;
  remote_desktop::ViewerLauncher _launcher;
  remote_desktop::ViewerLauncher::Attempt _attempt;
  BOOL _terminating;
}
- (void)render {
  _connect.title = @(Tr(_launcher.button_label()));
  _connect.enabled = _launcher.button_enabled();
  _code.enabled = _launcher.input_enabled();
  // Keep the native launch error visible across language changes.
  if (_launcher.message().id != Id::kEmpty)
    _status.stringValue = _launcher.message().id == Id::kReadyToConnect
        ? @(Tr(Id::kViewerReadySummary)) : base::SysUTF8ToNSString(_launcher.message().Render());
  CGFloat width = remote_desktop::LauncherButtonWidth(_connect);
  _connect.frame = NSMakeRect(466 - width, 58, width, 32);
  _code.frame = NSMakeRect(16, 57, NSMinX(_connect.frame) - 24, 34);
}
- (void)refreshLanguage {
  [_window refreshTitle];
  _code.placeholderAttributedString = [[NSAttributedString alloc]
      initWithString:@(Tr(Id::kCodeOrInvitation))
          attributes:@{ NSFontAttributeName:[NSFont systemFontOfSize:13],
                        NSForegroundColorAttributeName:NSColor.placeholderTextColor }];
  _heading.stringValue = @(Tr(Id::kViewerIntro));
  loc::InstallMacAppMenu(true);
  [self render];
}
- (void)open {
  _window = [[WRDLauncherWindow alloc] initForHost:NO];
  _window.delegate = self;
  _heading = [NSTextField labelWithString:@(Tr(Id::kViewerIntro))];
  _heading.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
  _heading.frame = NSMakeRect(16, 100, 445, 19);
  _code = [[NSTextField alloc] initWithFrame:NSZeroRect];
  // The rounded AppKit bezel clips the field editor to its small control size.
  _code.bezelStyle = NSTextFieldSquareBezel;
  _code.font = [NSFont monospacedDigitSystemFontOfSize:24 weight:NSFontWeightMedium];
  _code.delegate = self;
  _code.target = self;
  _code.action = @selector(connect:);
  _connect = remote_desktop::LauncherButton(@(Tr(Id::kConnect)), self, @selector(connect:), true);
  _status = [NSTextField wrappingLabelWithString:@""];
  remote_desktop::StyleLauncherStatus(_status);
  _status.frame = NSMakeRect(29, 0, 437, 32);
  for (NSView* view in @[ _heading, _code, _status, _connect ])
    [_window.contentView addSubview:view];
  [self validateInvitation];
  __weak WRDViewerLauncher* weakSelf = self;
  loc::WatchMacLanguage(_window.contentView, ^{ [weakSelf refreshLanguage]; });
  [_window center];
  [_window makeKeyAndOrderFront:nil];
  [_window makeFirstResponder:_code];
}
- (void)controlTextDidChange:(NSNotification*)note {
  [self validateInvitation];
}
- (void)validateInvitation {
  _launcher.InputChanged(base::SysNSStringToUTF8(_code.stringValue));
  [self render];
}
- (void)connect:(id)sender {
  if (_child) {
    [self stopSession];
    return;
  }
  _launcher.InputChanged(base::SysNSStringToUTF8(_code.stringValue));
  const auto started = _launcher.Start();
  if (!started)
    return;
  const auto attempt = *started;
  NSTask* child = [[NSTask alloc] init];
  child.executableURL = NSBundle.mainBundle.executableURL;
  NSMutableArray<NSString*>* args =
      [NSMutableArray arrayWithObject:@"--viewer-session"];
  const auto option = remote_desktop::SessionSignalingArgument();
  if (!option.empty())
    [args addObject:base::SysUTF8ToNSString(option) ?: @"--signaling-server="];
  if (base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
          "viewer-video-codec") == "h264") {
    [args addObject:@"--viewer-video-codec=h264"];
  }
  child.arguments = args;
  NSPipe* input = [NSPipe pipe];
  NSPipe* output = [NSPipe pipe];
  child.standardInput = input;
  child.standardOutput = output;
  NSError* error = nil;
  if (![child launchAndReturnError:&error]) {
    _launcher.LaunchFailed(attempt, Id::kEmpty);
    [self render];
    _status.stringValue = error.localizedDescription;
    return;
  }
  _child = child;
  _attempt = attempt;
  __weak WRDViewerLauncher* weakSelf = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                               remote_desktop::ViewerLauncher::kStartupTimeoutSeconds * NSEC_PER_SEC),
                 dispatch_get_main_queue(), ^{
    WRDViewerLauncher* owner = weakSelf;
    if (owner && owner->_launcher.awaiting_startup(attempt))
      [owner stopWithReason:remote_desktop::ViewerLauncher::StopReason::kSessionError];
  });
  [self render];
  NSData* invitation = [[_code.stringValue stringByAppendingString:@"\n"]
      dataUsingEncoding:NSUTF8StringEncoding];
  [input.fileHandleForWriting writeData:invitation error:nullptr];
  [input.fileHandleForWriting closeFile];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    FILE* stream = fdopen(dup(output.fileHandleForReading.fileDescriptor), "r");
    if (stream) {
      char* buffer = nullptr;
      size_t capacity = 0;
      ssize_t count;
      while ((count = getline(&buffer, &capacity, stream)) > 0) {
        std::string line(buffer, count);
        if (line.ends_with('\n'))
          line.pop_back();
        dispatch_async(dispatch_get_main_queue(), ^{
          if (self->_launcher.OnLine(attempt, line)) {
            if (self->_launcher.connected())
              self->_code.stringValue = @"";
            [self render];
          }
        });
      }
      free(buffer);
      fclose(stream);
    }
    [child waitUntilExit];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_child != child)
        return;
      self->_launcher.Finished(attempt, child.terminationStatus == 0);
      self->_child = nil;
      if (self->_terminating) {
        [NSApp replyToApplicationShouldTerminate:YES];
        return;
      }
      [self render];
    });
  });
}
- (void)stopSession {
  [self stopWithReason:remote_desktop::ViewerLauncher::StopReason::kUser];
}
- (void)stopWithReason:(remote_desktop::ViewerLauncher::StopReason)reason {
  NSTask* child = _child;
  if (!child.running || !_launcher.Stop(reason))
    return;
  const auto attempt = _attempt;
  [self render];
  [child terminate];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC),
                 dispatch_get_main_queue(), ^{
                   if (self->_launcher.should_force_stop(attempt) && child.running)
                     kill(child.processIdentifier, SIGKILL);
                 });
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
  if (!_child)
    return NSTerminateNow;
  _terminating = YES;
  [self stopSession];
  return NSTerminateLater;
}
- (void)windowWillClose:(NSNotification*)note {
  [NSApp terminate:nil];
}
@end

namespace remote_desktop {

int RunMacViewer(int argc, char** argv) {
  diagnostics::SetRole(false);
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  const auto* args = base::CommandLine::ForCurrentProcess();
  signal(SIGPIPE, SIG_IGN);
  if (args->HasSwitch("viewer-session") || args->HasSwitch("first-frame")) {
    if (args->HasSwitch("viewer-session"))
      WatchSessionLauncher();
    if (StopRequested() || !InitializeSessionIcu())
      return 2;
    std::string invitation;
    for (int c;
         invitation.size() <= 512 && (c = std::getchar()) != EOF && c != '\n';)
      invitation.push_back(static_cast<char>(c));
    if (!args->HasSwitch("first-frame")) {
      [NSApplication sharedApplication];
      loc::InstallMacAppMenu(true);
    }
    return RunViewer(std::move(invitation));
  }
  NSApplication* app = NSApplication.sharedApplication;
  [app setActivationPolicy:NSApplicationActivationPolicyRegular];
  loc::InstallMacAppMenu(true);
  __attribute__((objc_precise_lifetime)) WRDViewerLauncher* launcher =
      [[WRDViewerLauncher alloc] init];
  app.delegate = launcher;
  [launcher open];
  if (@available(macOS 14.0, *))
    [app activate];
  else
    [app activateIgnoringOtherApps:YES];
  [app run];
  app.delegate = nil;
  return 0;
}
}  // namespace remote_desktop
