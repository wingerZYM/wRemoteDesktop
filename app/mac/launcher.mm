#import "remote_desktop/app/mac/launcher.h"

#import <AppKit/AppKit.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/strings/sys_string_conversions.h"
#include "remote_desktop/app/host_launcher.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/editor.h"
#import "remote_desktop/app/l10n/mac_language.h"
#import "remote_desktop/app/mac/host_app.h"
#include "remote_desktop/app/mac/launch_options.h"
#import "remote_desktop/app/mac/launcher_window.h"
#include "remote_desktop/app/mac/viewer_app.h"
#include "remote_desktop/app/viewer_launcher.h"
#include "remote_desktop/host/host.h"
#include "remote_desktop/host/mac/host_platform.h"
#include "remote_desktop/shared/diagnostics.h"
#import "remote_desktop/shared/mac/local_action.h"
#include "remote_desktop/shared/runtime.h"

namespace rd = remote_desktop;
namespace loc = rd::l10n;
using loc::Id;
using loc::Tr;
using rd::HostLauncher;
using rd::MacRole;
using rd::ViewerLauncher;

namespace {
NSTextField* Label(NSView* parent,
                   NSRect rect,
                   CGFloat size,
                   bool bold = false) {
  auto* text = [NSTextField wrappingLabelWithString:@""];
  text.frame = rect;
  text.font = [NSFont
      systemFontOfSize:size
                weight:bold ? NSFontWeightSemibold : NSFontWeightRegular];
  text.textColor = bold ? NSColor.labelColor : NSColor.secondaryLabelColor;
  [parent addSubview:text];
  return text;
}

}  // namespace

@interface WRDLauncher
    : NSObject <NSApplicationDelegate, NSWindowDelegate, NSTextFieldDelegate>
- (void)open:(MacRole)role;
@end

@implementation WRDLauncher {
  WRDLauncherWindow* _window;
  NSView* _offer;
  NSView* _viewerCard;
  NSView* _hostCard;
  NSTextField* _offerTitle;
  NSTextField* _offerDetail;
  NSTextField* _hint;
  NSButton* _generate;
  NSTextField* _viewerTitle;
  NSTextField* _viewerStatus;
  NSTextField* _entry;
  NSButton* _connect;
  NSTextField* _hostTitle;
  NSTextField* _hostStatus;
  NSTextField* _code;
  NSButton* _copy;
  NSButton* _renew;
  NSButton* _back;
  NSButton* _settings;
  NSButton* _chat;
  NSButton* _audio;
  NSTextField* _clock;
  NSTextField* _footer;
  NSTextField* _notice;

  HostLauncher _host;
  ViewerLauncher _viewer;
  NSTask* _child;
  NSPipe* _input;
  NSTimer* _tick;
  NSTimer* _expiry;
  ViewerLauncher::Attempt _viewerAttempt;
  NSTimeInterval _viewerDeadline;
  NSTimeInterval _expires;
  NSTimeInterval _connected;
  NSTimeInterval _copied;
  MacRole _initial;
  Id _result;
  BOOL _hostPage;
  BOOL _replace;
  BOOL _returnHome;
  BOOL _quitting;
}

- (NSButton*)button:(NSView*)parent
               rect:(NSRect)rect
             action:(SEL)action
            primary:(BOOL)primary {
  auto* button = rd::LauncherButton(@"", self, action, primary);
  button.frame = rect;
  [parent addSubview:button];
  return button;
}

- (void)open:(MacRole)role {
  _initial = role;
  _hostPage = role == MacRole::kHost;
  _result = Id::kEmpty;
  _window = [[WRDLauncherWindow alloc] init];
  _window.delegate = self;
  NSView* root = _window.contentView;
  _offer = rd::LauncherCard(NSMakeRect(24, 66, 366, 342), true);
  _viewerCard = rd::LauncherCard(NSMakeRect(410, 66, 366, 342), false);
  _hostCard = rd::LauncherCard(NSMakeRect(92, 66, 616, 342), true);
  for (NSView* view in @[ _offer, _viewerCard, _hostCard ]) {
    [root addSubview:view];
  }

  _offerTitle = Label(_offer, NSMakeRect(22, 185, 322, 34), 23, true);
  _offerDetail = Label(_offer, NSMakeRect(22, 127, 322, 50), 14);
  _hint = Label(_offer, NSMakeRect(22, 86, 322, 22), 13, true);
  _hint.textColor = rd::LauncherAccent(true);
  _generate = [self button:_offer
                      rect:NSMakeRect(22, 22, 322, 40)
                    action:@selector(startHost:)
                   primary:NO];

  _viewerTitle = Label(_viewerCard, NSMakeRect(22, 185, 322, 34), 23, true);
  _viewerStatus = Label(_viewerCard, NSMakeRect(22, 121, 322, 56), 13);
  _viewerStatus.identifier = @"viewer-status";
  _entry = [[NSTextField alloc] initWithFrame:NSMakeRect(22, 77, 322, 38)];
  _entry.font = [NSFont monospacedDigitSystemFontOfSize:20
                                                 weight:NSFontWeightMedium];
  _entry.bezelStyle = NSTextFieldSquareBezel;
  _entry.delegate = self;
  _entry.target = self;
  _entry.action = @selector(connect:);
  [_viewerCard addSubview:_entry];
  _connect = [self button:_viewerCard
                     rect:NSMakeRect(22, 22, 322, 40)
                   action:@selector(connect:)
                  primary:YES];

  _hostTitle = Label(_hostCard, NSMakeRect(24, 185, 560, 34), 23, true);
  _hostStatus = Label(_hostCard, NSMakeRect(24, 132, 568, 50), 14);
  _code = Label(_hostCard, NSMakeRect(24, 83, 328, 40), 28, true);
  _code.font = [NSFont monospacedDigitSystemFontOfSize:28
                                                weight:NSFontWeightSemibold];
  _code.selectable = YES;
  _code.textColor = rd::LauncherAccent(true);
  _copy = [self button:_hostCard
                  rect:NSMakeRect(404, 87, 188, 38)
                action:@selector(copyCode:)
               primary:YES];
  _renew = [self button:_hostCard
                   rect:NSMakeRect(216, 22, 188, 36)
                 action:@selector(renew:)
                primary:NO];
  _back = [self button:_hostCard
                  rect:NSMakeRect(420, 22, 172, 36)
                action:@selector(back:)
               primary:NO];
  _settings = [self button:_hostCard
                      rect:NSMakeRect(24, 22, 176, 36)
                    action:@selector(permissions:)
                   primary:NO];
  _chat = [self button:_hostCard
                  rect:NSMakeRect(24, 22, 240, 36)
                action:@selector(chat:)
               primary:NO];
  _audio = [NSButton checkboxWithTitle:@""
                                target:self
                                action:@selector(audio:)];
  _audio.frame = NSMakeRect(24, 91, 380, 26);
  [_hostCard addSubview:_audio];

  _notice = Label(root, NSMakeRect(24, 38, 752, 24), 13, true);
  _footer = Label(root, NSMakeRect(24, 12, 520, 22), 12);
  _clock = Label(root, NSMakeRect(548, 12, 228, 22), 12, true);
  _clock.alignment = NSTextAlignmentRight;
  __weak WRDLauncher* weakSelf = self;
  loc::WatchMacLanguage(root, ^{
    [weakSelf refreshLanguage];
  });
  rd::prefs::SetActions([weakSelf] {
    WRDLauncher* owner = weakSelf;
    rd::prefs::Actions actions;
    if (owner && owner->_hostPage && owner->_host.connected()) {
      actions.push_back(rd::prefs::FocusAction(Id::kShareSystemAudio,
          owner->_host.can_change_audio(), owner->_host.shares_audio(), [weakSelf] {
            WRDLauncher* item = weakSelf;
            if (item) {
              [item->_window makeKeyAndOrderFront:nil];
              [item->_window makeFirstResponder:item->_audio];
            }
          }));
    }
    return actions;
  });
  [_window center];
  [_window makeKeyAndOrderFront:nil];
  _tick = [NSTimer timerWithTimeInterval:0.5
                                 repeats:YES
                                   block:^(NSTimer*) {
                                     [weakSelf checkViewerStartup];
                                     [weakSelf updateClock];
                                   }];
  [NSRunLoop.mainRunLoop addTimer:_tick forMode:NSRunLoopCommonModes];
  if (_hostPage) {
    [self startHost:nil];
  } else {
    [_window makeFirstResponder:role == MacRole::kViewer ? (NSView*)_entry
                                                         : _generate];
  }
}

- (void)refreshLanguage {
  loc::InstallMacAppMenu(true);
  _offerTitle.stringValue = @(Tr(Id::kGetHelp));
  _offerDetail.stringValue = @(Tr(Id::kGetHelpDetail));
  _generate.title = @(Tr(Id::kGenerateCode));
  _hint.stringValue = @(Tr(Id::kSingleUseHint));
  _entry.placeholderString = @(Tr(Id::kInvitationHint));
  _entry.accessibilityLabel = @(Tr(Id::kInvitationHint));
  _settings.title = @(Tr(Id::kCheckPermissions));
  _audio.title = @(Tr(Id::kShareSystemAudio));
  [self render];
}

- (void)updateClock {
  const auto now = NSProcessInfo.processInfo.systemUptime;
  if (_hostPage) {
    _copy.title = @(Tr(_copied > now ? Id::kCopiedCode : Id::kCopyCode));
  }
  if (!_expires && !_connected) {
    _clock.stringValue = @"";
    return;
  }
  int seconds = _expires ? std::max(0, static_cast<int>(ceil(_expires - now)))
                         : static_cast<int>(now - _connected);
  NSString* value =
      [NSString stringWithFormat:@"%02d:%02d", seconds / 60, seconds % 60];
  _clock.stringValue = base::SysUTF8ToNSString(
      loc::Message(_expires ? Id::kCodeCountdown : Id::kSessionDuration,
                   base::SysNSStringToUTF8(value))
          .Render());
}

- (void)render {
  const bool viewing = !_hostPage && _child;
  const bool home = !_hostPage && !viewing && _initial == MacRole::kHome;
  const bool sharing = _hostPage && _host.connected();
  _offer.hidden = !home;
  _viewerCard.hidden = _hostPage;
  [_viewerCard setFrameOrigin:NSMakePoint(home ? 410 : 217, 66)];
  _hostCard.hidden = !_hostPage;
  _footer.stringValue = @(Tr(sharing   ? Id::kSharingPrivacy
                             : viewing ? Id::kHelpingPrivacy
                                       : Id::kHomePrivacy));
  _notice.stringValue = home ? @(Tr(_result)) : @"";
  Id state = Id::kLocalNotShared;
  if (_hostPage) {
    const bool requested = _host.requested();
    const bool hasCode = _host.copy_enabled();
    if (sharing) {
      state = Id::kSharingNow;
    } else if (requested) {
      state = _host.status() == Id::kLocalApproved ? Id::kConnectingPeer
                                                   : Id::kWaitingLocally;
    } else if (hasCode) {
      state = Id::kWaitingForPeer;
    }
    _hostTitle.stringValue = @(Tr(sharing     ? Id::kSharingThisComputer
                                  : requested ? Id::kShareRequested
                                  : hasCode   ? Id::kGivePeerCode
                                              : Id::kGetHelp));
    _hostStatus.stringValue =
        @(Tr(_host.status() == Id::kCodeExpires ? Id::kHostWaitingCode
                                                : _host.status()));
    auto code = base::SysUTF8ToNSString(rd::DisplaySupportCode(_host.code()));
    if (![_code.stringValue isEqualToString:code]) {
      _code.stringValue = code;
    }
    _code.hidden = _copy.hidden = !hasCode;
    _copy.enabled = hasCode;
    _renew.hidden = requested;
    _renew.title = @(Tr(_child ? Id::kReplaceCode : _host.button_label()));
    _renew.enabled = !_child || hasCode;
    _settings.hidden = requested;
    _back.hidden = !_child && _initial == MacRole::kHost;
    _back.enabled = !_host.stopping();
    _back.title = @(Tr(_child ? Id::kStopAssistance : Id::kReturnHome));
    _audio.hidden = _chat.hidden = !sharing;
    _audio.state =
        _host.shares_audio() ? NSControlStateValueOn : NSControlStateValueOff;
    _audio.enabled = _host.can_change_audio();
    _chat.enabled = _host.unread().has_value();
    _chat.title = base::SysUTF8ToNSString(_host.ChatLabel());
  } else {
    const auto& message = _viewer.message();
    bool helping = viewing && message.id == Id::kFirstFrame;
    bool pending = viewing && message.id == Id::kAwaitingConsent;
    if (viewing) {
      state = helping   ? Id::kHelpingNow
              : pending ? Id::kRequestSent
                        : Id::kConnectingPeer;
    }
    _viewerTitle.stringValue = @(Tr(helping   ? Id::kRemoteActive
                                    : pending ? Id::kWaitForApproval
                                              : Id::kGiveHelp));
    _viewerStatus.stringValue = message.id == Id::kReadyToConnect
                                    ? @(Tr(Id::kViewerReadySummary))
                                : message.id == Id::kEnterHostCode
                                    ? @(Tr(Id::kGiveHelpDetail))
                                    : base::SysUTF8ToNSString(message.Render());
    _entry.enabled = _viewer.input_enabled();
    _entry.hidden = viewing && _initial == MacRole::kHome;
    _connect.title = @(Tr(home ? Id::kConnectPeer : _viewer.button_label()));
    _connect.enabled = _viewer.button_enabled();
  }
  [_window setSessionStatus:@(Tr(state))];
  [self updateClock];
}

- (void)controlTextDidChange:(NSNotification*)note {
  if (_hostPage || _child) {
    return;
  }
  if (_result != Id::kSaveUnconfirmed)
    _result = Id::kEmpty;
  _viewer.InputChanged(base::SysNSStringToUTF8(_entry.stringValue));
  [self render];
}

- (void)connect:(id)sender {
  if (_hostPage || _quitting) {
    return;
  }
  if (_child) {
    if (sender == _connect) {
      [self stop];
    }
    return;
  }
  _viewer.InputChanged(base::SysNSStringToUTF8(_entry.stringValue));
  const auto attempt = _viewer.Start();
  if (attempt) {
    [self launch:*attempt];
  } else {
    [self render];
  }
}

- (void)startHost:(id)sender {
  if (_initial == MacRole::kViewer || _child || _quitting) {
    return;
  }
  _hostPage = YES;
  _entry.stringValue = @"";
  _viewer.InputChanged("");
  if (!rd::HasMacDesktop()) {
    _host.SetIdleStatus(Id::kMacUnlock);
  } else if (!rd::HasScreenPermission() || !rd::HasInputPermission()) {
    _host.SetIdleStatus(Id::kMacPermissionsNeeded);
  } else if (auto attempt = _host.Start()) {
    _viewer.ResetForHosting();
    [self launch:*attempt];
    return;
  }
  [self render];
  [_window makeFirstResponder:_settings];
}

- (void)recheck {
  if (_hostPage && !_child && !_window.attachedSheet &&
      _host.status() == Id::kMacPermissionsNeeded && rd::HasMacDesktop() &&
      rd::HasScreenPermission() && rd::HasInputPermission()) {
    [self startHost:nil];
  }
}
- (void)applicationDidBecomeActive:(NSNotification*)note {
  [self recheck];
}
- (void)permissions:(id)sender {
  if (_hostPage && !_host.requested()) {
    rd::ShowMacPermissions(_window, ^{
      [self recheck];
    });
  }
}

- (void)back:(id)sender {
  if (!_hostPage) {
    return;
  }
  if (_child) {
    _returnHome = YES;
    [self stop];
  } else if (_initial == MacRole::kHome) {
    _hostPage = NO;
    _result = Id::kEmpty;
    [self render];
    [_window makeFirstResponder:_generate];
  }
}

- (void)renew:(id)sender {
  if (!_hostPage) {
    return;
  }
  if (!_child) {
    [self startHost:nil];
  } else if (_host.copy_enabled()) {
    _replace = YES;
    [self stop];
  }
}

- (void)copyCode:(id)sender {
  if (!_hostPage || !_host.copy_enabled()) {
    return;
  }
  NSPasteboard* board = NSPasteboard.generalPasteboard;
  [board clearContents];
  if ([board setString:base::SysUTF8ToNSString(_host.code())
               forType:NSPasteboardTypeString]) {
    _copied = NSProcessInfo.processInfo.systemUptime + 2;
    [self updateClock];
  }
}

- (void)chat:(id)sender {
  if (!_hostPage || !_chat.enabled || !_child.running || _host.stopping() ||
      !rd::IsLocalMacAction(NSApp.currentEvent)) {
    return;
  }
  const char command = rd::kOpenChatCommand;
  if (![_input.fileHandleForWriting writeData:[NSData dataWithBytes:&command
                                                             length:1]
                                        error:nil]) {
    _host.DisableChat();
    [self render];
  }
}

- (void)audio:(id)sender {
  if (_hostPage && _child.running && _host.can_change_audio() &&
      rd::IsLocalMacAction(NSApp.currentEvent)) {
    const char command = _host.shares_audio() ? rd::kDisableAudioCommand
                                              : rd::kEnableAudioCommand;
    if ([_input.fileHandleForWriting writeData:[NSData dataWithBytes:&command
                                                              length:1]
                                         error:nil]) {
      _host.RequestAudioChange();
    } else {
      _host.ReportAudioFailure();
    }
  }
  [self render];
}

- (void)clearExpiry {
  [_expiry invalidate];
  _expiry = nil;
  _expires = 0;
}

- (void)updateExpiry:(HostLauncher::Attempt)attempt {
  if (!_host.awaiting_claim(attempt)) {
    [self clearExpiry];
  } else if (!_expiry) {
    _expires = NSProcessInfo.processInfo.systemUptime +
               rd::kSupportCodeLifetimeSeconds;
    __weak WRDLauncher* weakSelf = self;
    _expiry = [NSTimer
        timerWithTimeInterval:rd::kSupportCodeLifetimeSeconds
                      repeats:NO
                        block:^(NSTimer*) {
                          WRDLauncher* owner = weakSelf;
                          if (owner && owner->_host.awaiting_claim(attempt)) {
                            [owner stopHost:HostLauncher::AfterStop::kExpired];
                          }
                        }];
    [NSRunLoop.mainRunLoop addTimer:_expiry forMode:NSRunLoopCommonModes];
  }
}

- (void)forceStopIfNeeded {
  NSTask* child = _child;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC),
                 dispatch_get_main_queue(), ^{
                   if (self->_child == child && child.running) {
                     kill(child.processIdentifier, SIGKILL);
                   }
                 });
}

- (void)stopHost:(HostLauncher::AfterStop)reason {
  if (!_child || !_host.Stop(reason)) {
    return;
  }
  [self clearExpiry];
  [_input.fileHandleForWriting closeFile];
  [self forceStopIfNeeded];
  [self render];
}

- (void)stopViewer:(ViewerLauncher::StopReason)reason {
  if (!_child || !_viewer.Stop(reason)) {
    return;
  }
  if (_child.running) {
    [_child terminate];
  }
  [self forceStopIfNeeded];
  [self render];
}

// A busy main queue can deliver the first line before an overdue timer.
// Use the same monotonic deadline for the clock tick and incoming progress.
- (void)checkViewerStartup {
  if (_viewerDeadline && _viewer.awaiting_startup(_viewerAttempt) &&
      NSProcessInfo.processInfo.systemUptime >= _viewerDeadline) {
    [self stopViewer:ViewerLauncher::StopReason::kSessionError];
  }
}

- (void)stop {
  if (_hostPage) {
    [self stopHost:_replace ? HostLauncher::AfterStop::kRenew
                            : HostLauncher::AfterStop::kEnd];
  } else {
    [self stopViewer:ViewerLauncher::StopReason::kUser];
  }
}

- (void)received:(const std::string&)line attempt:(uint64_t)attempt {
  if (_hostPage) {
    if (!_host.OnLine(attempt, line)) {
      return;
    }
    [self updateExpiry:attempt];
  } else {
    [self checkViewerStartup];
    if (!_viewer.OnLine(attempt, line)) {
      return;
    }
    if (_viewer.stopping()) {
      [self forceStopIfNeeded];
    }
  }
  if (!_connected && (_hostPage ? _host.connected() : _viewer.connected())) {
    _connected = NSProcessInfo.processInfo.systemUptime;
    if (!_hostPage) {
      _entry.stringValue = @"";
    }
  }
  [self render];
}

- (void)finished:(uint64_t)attempt {
  [self clearExpiry];
  _viewerDeadline = 0;
  _connected = _copied = 0;
  bool ok = _child.terminationStatus == 0;
  if (_hostPage) {
    bool home =
        _initial == MacRole::kHome && (_returnHome || _host.requested());
    _host.Finished(attempt, ok);
    if (home) {
      _hostPage = NO;
      _result = _host.status();
    }
  } else {
    _viewer.Finished(attempt, ok);
  }
  _child = nil;
  _input = nil;
  if (_quitting) {
    [NSApp replyToApplicationShouldTerminate:YES];
    return;
  }
  if (_replace) {
    _replace = NO;
    [self startHost:nil];
    return;
  }
  [self render];
  [_window makeFirstResponder:_hostPage ? (NSView*)_renew : _entry];
}

// Only the main queue changes the active role. Drain the pipe before handling
// process exit, so a late status or timeout can never affect the next child.
- (void)launch:(uint64_t)attempt {
  _result = Id::kEmpty;
  _returnHome = _replace = NO;
  NSTask* child = [[NSTask alloc] init];
  child.executableURL = NSBundle.mainBundle.executableURL;
  NSMutableArray<NSString*>* args = [NSMutableArray array];
  for (const auto& arg : rd::MacSessionArguments(_hostPage)) {
    [args addObject:base::SysUTF8ToNSString(arg) ?: @"--signaling-server="];
  }
  child.arguments = args;
  NSPipe* pipe = [NSPipe pipe];
  _input = [NSPipe pipe];
  child.standardInput = _input;
  child.standardOutput = pipe;
  if (![child launchAndReturnError:nil]) {
    if (_hostPage) {
      _host.LaunchFailed(attempt);
    } else {
      _viewer.LaunchFailed(attempt);
    }
    _input = nil;
    [self render];
    return;
  }
  _child = child;
  if (!_hostPage) {
    _viewerAttempt = attempt;
    _viewerDeadline = NSProcessInfo.processInfo.systemUptime +
                      ViewerLauncher::kStartupTimeoutSeconds;
    NSData* invitation = [[_entry.stringValue stringByAppendingString:@"\n"]
        dataUsingEncoding:NSUTF8StringEncoding];
    if (![_input.fileHandleForWriting writeData:invitation error:nil]) {
      [self stopViewer:ViewerLauncher::StopReason::kSessionError];
    }
    [_input.fileHandleForWriting closeFile];
  }
  [self render];
  [_window makeFirstResponder:_hostPage ? _back : _connect];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    int fd = dup(pipe.fileHandleForReading.fileDescriptor);
    FILE* stream = fd < 0 ? nullptr : fdopen(fd, "r");
    if (stream) {
      char* buffer = nullptr;
      size_t size = 0;
      ssize_t length;
      while ((length = getline(&buffer, &size, stream)) > 0) {
        std::string line(buffer, length);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
          line.pop_back();
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          if (self->_child == child) {
            [self received:line attempt:attempt];
          }
        });
      }
      free(buffer);
      fclose(stream);
    } else {
      if (fd >= 0) {
        close(fd);
      }
      dispatch_async(dispatch_get_main_queue(), ^{
        if (self->_child == child) {
          [self stop];
        }
      });
    }
    [child waitUntilExit];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (self->_child == child) {
        [self finished:attempt];
      }
    });
  });
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
  [_tick invalidate];
  if (!_child) {
    return NSTerminateNow;
  }
  _quitting = YES;
  [self stop];
  return NSTerminateLater;
}

- (void)windowWillClose:(NSNotification*)note {
  rd::prefs::SetActions({});
  [NSApp terminate:nil];
}
@end

namespace remote_desktop {
int RunMacDesktop(int argc, char** argv, MacRole initial) {
  base::AtExitManager exit;
  base::CommandLine::Init(argc, argv);
  const auto options =
      ParseMacLaunch(*base::CommandLine::ForCurrentProcess(), initial);
  if (!options) {
    return 2;
  }
  signal(SIGPIPE, SIG_IGN);
  if (options->check_permissions) {
    return PrintMacPermissions();
  }
  if (options->session || options->first_frame) {
    const bool host = options->role == MacRole::kHost;
    diagnostics::SetRole(host);
    return host ? RunMacHostSession()
                : RunMacViewerSession(options->session, options->first_frame);
  }
  initial = options->role;
  if (initial == MacRole::kHost && !HasMacGraphicSession()) {
    Status("NO_DESKTOP");
    return 1;
  }
  NSApplication* app = NSApplication.sharedApplication;
  [app setActivationPolicy:NSApplicationActivationPolicyRegular];
  __attribute__((objc_precise_lifetime)) WRDLauncher* launcher =
      [[WRDLauncher alloc] init];
  app.delegate = launcher;
  [launcher open:initial];
  if (@available(macOS 14.0, *)) {
    [app activate];
  } else {
    [app activateIgnoringOtherApps:YES];
  }
  [app run];
  app.delegate = nil;
  return 0;
}
}  // namespace remote_desktop
