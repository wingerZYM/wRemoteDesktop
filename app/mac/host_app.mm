#include "remote_desktop/shared/diagnostics.h"
#import <AppKit/AppKit.h>

#import "remote_desktop/app/mac/launcher_window.h"

#import "remote_desktop/shared/mac/local_action.h"

#include <signal.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/strings/sys_string_conversions.h"
#include "remote_desktop/app/mac/host_app.h"
#include "remote_desktop/app/session_icu.h"
#include "remote_desktop/app/shell.h"
#include "remote_desktop/app/host_launcher.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/mac/host_platform.h"
#include "remote_desktop/shared/runtime.h"

#include "remote_desktop/app/l10n/language.h"
#import "remote_desktop/app/l10n/mac_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

@interface WRDHostWindow : NSObject <NSApplicationDelegate, NSWindowDelegate>
- (void)open;
@end

@implementation WRDHostWindow {
  WRDLauncherWindow* _window;
  NSTextField* _heading;
  NSTextField* _code;
  NSPopUpButton* _permissionsMenu;
  NSTextField* _status;
  remote_desktop::HostLauncher _launcher;
  remote_desktop::HostLauncher::Attempt _attempt;
  NSButton* _start;
  NSButton* _copy;
  NSButton* _chat;
  NSTextField* _options;
  NSButton* _audio;
  NSButton* _settings;
  NSTask* _session;
  NSTimer* _expiry;
  NSPipe* _input;
  BOOL _quitting;
}
- (void)render {
  _audio.enabled = _launcher.can_change_audio();
  _audio.state = _launcher.shares_audio() ? NSControlStateValueOn : NSControlStateValueOff;
  _start.title = @(Tr(_launcher.button_label()));
  _start.enabled = _launcher.button_enabled();
  NSString* code = base::SysUTF8ToNSString(remote_desktop::DisplaySupportCode(_launcher.code()));
  if (![_code.stringValue isEqualToString:code])
    _code.stringValue = code;
  _copy.enabled = _launcher.copy_enabled();
  _chat.enabled = _launcher.unread().has_value();
  _chat.title = base::SysUTF8ToNSString(_launcher.ChatLabel());
  // A native NSTask launch error stays visible when the language changes.
  if (_launcher.status() != Id::kEmpty)
    _status.stringValue = @(Tr(_launcher.status() == Id::kCodeExpires
                                  ? Id::kHostWaitingCode : _launcher.status()));
  CGFloat width = remote_desktop::LauncherButtonWidth(_copy);
  _copy.frame = NSMakeRect(466 - width, 132, width, 32);
}
- (void)refreshLanguage {
  loc::InstallMacAppMenu(false);
  [_window refreshTitle];
  _copy.title = @(Tr(Id::kCopyCode));
  _heading.stringValue = @(Tr(Id::kHostIntro));
  _options.stringValue = @(Tr(Id::kAssistanceOptions));
  _audio.title = @(Tr(Id::kShareSystemAudio));
  _settings.title = @(Tr(Id::kCheckPermissions));
  [_permissionsMenu itemAtIndex:0].title = @(Tr(Id::kSharingPermissions));
  [_permissionsMenu itemAtIndex:1].title = _settings.title;
  [_permissionsMenu synchronizeTitleAndSelectedItem];
  [self render];
}
- (void)open {
  _window = [[WRDLauncherWindow alloc] initForHost:YES];
  [_window setContentSize:NSMakeSize(482, 208)];
  _window.delegate = self;
  _options = [NSTextField labelWithString:@(Tr(Id::kAssistanceOptions))];
  _options.frame = NSMakeRect(16, 85, 132, 19);
  _audio = [NSButton checkboxWithTitle:@(Tr(Id::kShareSystemAudio))
                                target:self action:@selector(changeAudio:)];
  _audio.frame = NSMakeRect(154, 83, 310, 22);
  _heading = [NSTextField labelWithString:@(Tr(Id::kHostIntro))];
  _heading.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
  _heading.frame = NSMakeRect(16, 173, 260, 19);
  _code = [NSTextField labelWithString:@""];
  _code.selectable = YES;
  _code.font = [NSFont monospacedDigitSystemFontOfSize:27 weight:NSFontWeightSemibold];
  _code.textColor = remote_desktop::LauncherAccent();
  _code.frame = NSMakeRect(16, 131, 290, 36);
  _copy = remote_desktop::LauncherButton(@(Tr(Id::kCopyCode)), self, @selector(copyCode:), true);
  _start = remote_desktop::LauncherButton(@(Tr(Id::kGenerateCode)), self, @selector(toggle:), false);
  _start.frame = NSMakeRect(274, 168, 192, 27);
  _start.alignment = NSTextAlignmentRight;
  _status = [NSTextField wrappingLabelWithString:@""];
  remote_desktop::StyleLauncherStatus(_status);
  _status.frame = NSMakeRect(29, 40, 437, 32);
  _settings = remote_desktop::LauncherButton(@(Tr(Id::kCheckPermissions)), self, @selector(permissions:), false);
  _settings.frame = NSMakeRect(16, 5, 226, 30);
  _settings.alignment = NSTextAlignmentLeft;
  _chat = remote_desktop::LauncherButton(@(Tr(Id::kChat)), self, @selector(openChat:), false);
  _chat.frame = NSMakeRect(254, 5, 212, 30);
  _chat.alignment = NSTextAlignmentRight;
  _permissionsMenu = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(14, 5, 150, 30) pullsDown:YES];
  _permissionsMenu.bordered = NO;
  _permissionsMenu.font = [NSFont systemFontOfSize:13];
  _permissionsMenu.alignment = NSTextAlignmentLeft;
  [_permissionsMenu addItemWithTitle:@(Tr(Id::kSharingPermissions))];
  [_permissionsMenu addItemWithTitle:@(Tr(Id::kCheckPermissions))];
  NSMenuItem* check = [_permissionsMenu itemAtIndex:1];
  check.target = self;
  check.action = @selector(permissions:);
  [self refreshPermissionShortcut];
  for (NSView* v in @[ _heading, _code, _copy, _status, _start, _settings, _permissionsMenu, _chat, _options, _audio ])
    [_window.contentView addSubview:v];
  __weak WRDHostWindow* weakSelf = self;
  loc::WatchMacLanguage(_window.contentView, ^{ [weakSelf refreshLanguage]; });
  [_window center];
  [_window makeKeyAndOrderFront:nil];
  [self start];
}
- (void)changeAudio:(id)sender {
  if (_session.running && _launcher.can_change_audio() &&
      remote_desktop::IsLocalMacAction(NSApp.currentEvent)) {
    const char command = _launcher.shares_audio() ? remote_desktop::kDisableAudioCommand
                                                  : remote_desktop::kEnableAudioCommand;
    if ([_input.fileHandleForWriting writeData:[NSData dataWithBytes:&command length:1] error:nil])
      _launcher.RequestAudioChange();
    else
      _launcher.ReportAudioFailure();
  }
  [self render];
}
- (void)openChat:(id)sender {
  if (!_chat.enabled || !_session.running || _launcher.stopping() ||
      !remote_desktop::IsLocalMacAction(NSApp.currentEvent))
    return;
  const char command = remote_desktop::kOpenChatCommand;
  NSData* data = [NSData dataWithBytes:&command length:1];
  if (![_input.fileHandleForWriting writeData:data error:nil]) {
    _launcher.DisableChat();
    [self render];
  }
}
- (void)copyCode:(id)sender {
  if (!_copy.enabled || !_code.stringValue.length)
    return;
  NSPasteboard* board = NSPasteboard.generalPasteboard;
  [board clearContents];
  [board setString:base::SysUTF8ToNSString(_launcher.code()) forType:NSPasteboardTypeString];
}
- (BOOL)checkDesktop {
  if (remote_desktop::HasMacDesktop())
    return YES;
  _launcher.SetIdleStatus(Id::kMacUnlock);
  [self render];
  return NO;
}
- (void)refreshPermissionShortcut {
  BOOL ready = remote_desktop::HasScreenPermission() && remote_desktop::HasInputPermission();
  _settings.hidden = ready;
  _permissionsMenu.hidden = !ready;
}
- (void)applicationDidBecomeActive:(NSNotification*)note {
  [self refreshPermissionShortcut];
  if (_settings.hidden && _launcher.status() == Id::kMacPermissionsNeeded)
    [self start];
}
- (void)permissions:(id)sender {
  [self refreshPermissionShortcut];
  const bool desktop = remote_desktop::HasMacDesktop();
  const bool screen = remote_desktop::HasScreenPermission();
  const bool input = remote_desktop::HasInputPermission();
  NSString* next;
  if (!desktop) {
    next = @(Tr(Id::kMacPermissionUnlock));
  } else if (!screen || !input) {
    next = @(Tr(Id::kMacPermissionSettings));
  } else {
    next = @(Tr(Id::kMacPermissionsReady));
  }
  NSAlert* alert = [[NSAlert alloc] init];
  alert.messageText = @(Tr(Id::kPermissionsTitle));
  alert.informativeText = [NSString stringWithFormat:
      @(Tr(Id::kPermissionDetails)),
      NSUserName(), desktop ? @(Tr(Id::kAvailable)) : @(Tr(Id::kUnavailable)), screen ? @(Tr(Id::kGranted)) : @(Tr(Id::kNotGranted)),
      input ? @(Tr(Id::kGranted)) : @(Tr(Id::kNotGranted)), next];
  [alert addButtonWithTitle:@(Tr(Id::kDone))];
  [alert addButtonWithTitle:@(Tr(Id::kScreenSettings))];
  [alert addButtonWithTitle:@(Tr(Id::kAccessibilitySettings))];
  [alert beginSheetModalForWindow:_window completionHandler:^(NSModalResponse response) {
    using Permission = remote_desktop::MacHostPermission;
    if (response == NSAlertSecondButtonReturn) {
      remote_desktop::OpenMacHostPermissionSettings(Permission::kScreenRecording);
    } else if (response == NSAlertThirdButtonReturn) {
      remote_desktop::OpenMacHostPermissionSettings(Permission::kAccessibility);
    } else if (response == NSAlertFirstButtonReturn && !self->_session &&
               desktop && screen && input) {
      [self start];
    }
  }];
}
- (void)toggle:(id)sender {
  if (_session)
    [self stop];
  else
    [self start];
}
- (void)start {
  [self refreshPermissionShortcut];
  if (_session || ![self checkDesktop])
    return;
  if (!remote_desktop::HasScreenPermission() ||
      !remote_desktop::HasInputPermission()) {
    _launcher.SetIdleStatus(Id::kMacPermissionsNeeded);
    [self render];
    return;
  }
  const auto started = _launcher.Start();
  if (!started)
    return;
  const auto attempt = *started;
  NSTask* child = [[NSTask alloc] init];
  child.executableURL = NSBundle.mainBundle.executableURL;
  NSMutableArray* args = [NSMutableArray arrayWithObject:@"--desktop-session"];
  const auto option = remote_desktop::SessionSignalingArgument();
  if (!option.empty())
    [args addObject:base::SysUTF8ToNSString(option) ?: @"--signaling-server="];
  child.arguments = args;
  NSPipe* output = [NSPipe pipe];
  _input = [NSPipe pipe];
  child.standardInput = _input;
  child.standardOutput = output;
  NSError* error = nil;
  if (![child launchAndReturnError:&error]) {
    _launcher.LaunchFailed(attempt, Id::kEmpty);
    [self render];
    _status.stringValue = error.localizedDescription;
    _input = nil;
    return;
  }
  _attempt = attempt;
  _session = child;
  [self render];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    FILE* stream = fdopen(dup(output.fileHandleForReading.fileDescriptor), "r");
    if (stream) {
      char* line = nullptr;
      size_t capacity = 0;
      while (getline(&line, &capacity, stream) >= 0) {
        std::string state(line);
        while (!state.empty() && (state.back() == '\n' || state.back() == '\r'))
          state.pop_back();
        dispatch_async(dispatch_get_main_queue(), ^{
          if (self->_launcher.OnLine(attempt, state)) {
            [self updateExpiry];
            [self render];
          }
        });
      }
      free(line);
      fclose(stream);
    }
    [child waitUntilExit];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_session != child)
        return;
      self->_launcher.Finished(attempt, child.terminationStatus == 0);
      [self updateExpiry];
      self->_session = nil;
      self->_input = nil;
      [self render];
      if (self->_quitting)
        [NSApp replyToApplicationShouldTerminate:YES];
    });
  });
}
- (void)updateExpiry {
  const auto attempt = _attempt;
  if (!_launcher.awaiting_claim(attempt)) {
    [_expiry invalidate];
    _expiry = nil;
  } else if (!_expiry) {
    __weak WRDHostWindow* weakSelf = self;
    _expiry = [NSTimer timerWithTimeInterval:remote_desktop::kSupportCodeLifetimeSeconds
        repeats:NO block:^(NSTimer*) {
      WRDHostWindow* owner = weakSelf;
      if (owner && owner->_launcher.awaiting_claim(attempt))
        [owner stopAfter:remote_desktop::HostLauncher::AfterStop::kExpired];
    }];
    [NSRunLoop.mainRunLoop addTimer:_expiry forMode:NSRunLoopCommonModes];
  }
}
- (void)stop {
  [self stopAfter:remote_desktop::HostLauncher::AfterStop::kEnd];
}
- (void)stopAfter:(remote_desktop::HostLauncher::AfterStop)after {
  if (!_session || !_launcher.Stop(after))
    return;
  const auto attempt = _attempt;
  [self updateExpiry];
  [self render];
  [_input.fileHandleForWriting closeFile];
  NSTask* child = _session;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC),
                 dispatch_get_main_queue(), ^{
                   if (self->_launcher.should_force_stop(attempt) && child.running)
                     kill(child.processIdentifier, SIGKILL);
                 });
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
  if (!_session)
    return NSTerminateNow;
  _quitting = YES;
  [self stop];
  return NSTerminateLater;
}
- (void)windowWillClose:(NSNotification*)note {
  [NSApp terminate:nil];
}
@end

namespace remote_desktop {
int RunMacHost(int argc, char** argv) {
  diagnostics::SetRole(true);
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  const auto* args = base::CommandLine::ForCurrentProcess();
  if (args->HasSwitch("check-permissions")) {
    std::printf("desktop=%d screen_recording=%d accessibility=%d\n",
                HasMacDesktop(), HasScreenPermission(), HasInputPermission());
    return 0;
  }
  signal(SIGPIPE, SIG_IGN);
  if (args->HasSwitch("desktop-session")) {
    WatchSessionLauncher();
    if (!InitializeSessionIcu() || !LoadMacHostResources()) {
      Status("HOST_ERROR");
      return 1;
    }
    return RunHost();
  }
  if (!HasMacGraphicSession()) {
    Status("NO_DESKTOP");
    return 1;
  }
  NSApplication* app = NSApplication.sharedApplication;
  [app setActivationPolicy:NSApplicationActivationPolicyRegular];
  __attribute__((objc_precise_lifetime)) WRDHostWindow* controller =
      [[WRDHostWindow alloc] init];
  app.delegate = controller;
  [controller open];
  if (@available(macOS 14.0, *))
    [app activate];
  else
    [app activateIgnoringOtherApps:YES];
  [app run];
  app.delegate = nil;
  return 0;
}
}  // namespace remote_desktop
