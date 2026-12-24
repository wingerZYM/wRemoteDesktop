#import "remote_desktop/host/mac/sharing_ui.h"
#include "remote_desktop/host/manual_control.h"
#import "remote_desktop/shared/mac/local_action.h"

#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/app/l10n/language.h"
#import "remote_desktop/app/l10n/mac_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace {
NSImage* SharingIcon() {
  // The continue-sharing window also loads this bundle resource by this name.
  NSURL* url = [NSBundle.mainBundle URLForResource:@"chromoting128" withExtension:@"png"];
  return url ? [[NSImage alloc] initWithContentsOfURL:url] : nil;
}
}  // namespace

NSAlert* WRDSharingPrompt(id target, SEL cancelAction, SEL acceptAction) {
  loc::ReloadLanguageForPrompt();
  NSAlert* alert = [[NSAlert alloc] init];
  alert.icon = SharingIcon();
  alert.messageText = @(Tr(Id::kRequestQuestion));
  alert.informativeText = [NSString stringWithFormat:@"%@\n%@", @(Tr(Id::kConsentDetail)),
                                                    @(Tr(Id::kConsentReminderNote))];
  NSPopUpButton* interval = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 260, 26) pullsDown:NO];
  for (auto id : {Id::kPrefMinutes15, Id::kPrefMinutes30, Id::kPrefMinutes60,
                  Id::kPrefUnlimited})
    [interval addItemWithTitle:[NSString stringWithFormat:@"%@ · %@", @(Tr(Id::kPrefReminder)), @(Tr(id))]];
  [interval sizeToFit];
  [interval selectItemAtIndex:remote_desktop::prefs::Session()[remote_desktop::prefs::kReminder]];
  alert.accessoryView = interval;
  NSButton* cancel = [alert addButtonWithTitle:@(Tr(Id::kCancel))];
  cancel.target = target;
  cancel.action = cancelAction;
  NSButton* allow = [alert addButtonWithTitle:@(Tr(Id::kAllow))];
  allow.target = target;
  allow.action = acceptAction;
  [alert layout];
  alert.window.title = @(Tr(Id::kRequestTitle));
  allow.keyEquivalent = @"";
  alert.window.defaultButtonCell = cancel.cell;
  alert.window.initialFirstResponder = cancel;
  [alert.window makeFirstResponder:cancel];
  return alert;
}

// Keep the upstream window (including its drag handle or move button) and
// size all controls together. The detail text never competes with Stop.
@interface WRDSharingBarView : NSView
@property(nonatomic, strong) NSImageView* icon;
@property(nonatomic, strong) NSTextField* heading;
@property(nonatomic, strong) NSTextField* detail;
@property(nonatomic, strong) NSButton* more;
@property(nonatomic, strong) NSButton* stop;
@property(nonatomic, strong) NSButton* pauseButton;
@property(nonatomic, strong) NSButton* alignment;
@property(nonatomic, copy) void (^updateAlignment)();
@property(nonatomic) CGFloat maxWidth;
- (void)refresh;
@end

@implementation WRDSharingBarView
@synthesize pauseButton = _pauseButton;
@synthesize icon = _icon, heading = _heading, detail = _detail;
@synthesize more = _more, stop = _stop, alignment = _alignment;
@synthesize updateAlignment = _updateAlignment, maxWidth = _maxWidth;
- (BOOL)isFlipped {
  return YES;
}
- (BOOL)mouseDownCanMoveWindow {
  return YES;
}

- (void)toggleInput:(id)sender {
  if (!self.detail.hidden && remote_desktop::IsLocalMacAction(NSApp.currentEvent)) {
    remote_desktop::ManualControl::Get().Toggle();
    [self refresh];
  }
}

- (void)toggleDetails:(id)sender {
  self.detail.hidden = !self.detail.hidden;
  [self refresh];
}

- (void)screenChanged:(NSNotification*)notification {
  [self refresh];
}

- (void)refresh {
  NSWindow* owner = self.window;
  if (!owner) {
    return;
  }
  owner.title = @(Tr(Id::kSharingTitle));
  const bool paused = remote_desktop::ManualControl::Get().paused();
  self.heading.stringValue = @(Tr(paused ? Id::kSharingPaused : Id::kSharingHeading));
  self.pauseButton.hidden = self.detail.hidden;
  self.pauseButton.title = @(Tr(paused ? Id::kResumeRemote : Id::kPauseRemote));
  self.detail.stringValue = @(Tr(Id::kSharingDetail));
  self.stop.title = @(Tr(Id::kStopSharing));
  // Reserve the same space for both labels so Stop stays under the pointer.
  self.more.title = @(Tr(Id::kSharingMore));
  [self.more sizeToFit];
  NSSize more = self.more.frame.size;
  self.more.title = @(Tr(Id::kSharingLess));
  [self.more sizeToFit];
  more.width = MAX(more.width, NSWidth(self.more.frame));
  if (self.detail.hidden)
    self.more.title = @(Tr(Id::kSharingMore));

  NSRect previous = owner.frame;
  NSScreen* screen =
      self.alignment ? NSScreen.screens.firstObject : owner.screen;
  NSRect work = (screen ?: NSScreen.mainScreen).visibleFrame;
  CGFloat limit = self.maxWidth ?: NSWidth(work);
  const CGFloat gap = 6, pad = 8, inset = 5;
  const CGFloat left = self.alignment ? pad + 24 + gap : 22;
  const CGFloat start = left + 18 + gap;
  [self.stop sizeToFit];
  const NSSize stop = self.stop.frame.size;
  const CGFloat actions = more.width + gap + stop.width;
  const CGFloat buttons = MAX(stop.height, more.height);
  const CGFloat title = ceil([self.heading.cell cellSize].width) + 4;
  const CGFloat normal = start + title + gap + actions + pad;
  const CGFloat width = limit > 0 ? MIN(normal, limit) : normal;
  const BOOL stacked = width < normal;
  const CGFloat textWidth =
      MAX(1, width - start - pad - (stacked ? 0 : actions + gap));
  auto textHeight = [](NSTextField* field, CGFloat available) {
    NSRect bounds = NSMakeRect(0, 0, available, CGFLOAT_MAX);
    return ceil([field.cell cellSizeForBounds:bounds].height) + 2;
  };
  const CGFloat text = textHeight(self.heading, textWidth);
  const CGFloat row = MAX(24, MAX(text, stacked ? 0 : buttons));
  const CGFloat center = inset + row / 2;
  const CGFloat y = stacked ? inset + row + gap + buttons / 2 : center;
  self.alignment.frame = NSMakeRect(pad, floor(center - 12), 24, 24);
  self.icon.frame = NSMakeRect(left, floor(center - 9), 18, 18);
  self.heading.frame =
      NSMakeRect(start, floor(center - text / 2), textWidth, text);
  self.more.frame =
      NSMakeRect(width - pad - actions, floor(y - more.height / 2), more.width,
                 more.height);
  self.stop.frame =
      NSMakeRect(width - pad - stop.width, floor(y - stop.height / 2),
                 stop.width, stop.height);
  CGFloat bottom = ceil(y + buttons / 2);
  if (!self.detail.hidden) {
    const CGFloat bodyWidth = width - left - pad;
    self.detail.frame = NSMakeRect(left, bottom + gap, bodyWidth,
                                   textHeight(self.detail, bodyWidth));
    [self.pauseButton sizeToFit];
    NSSize action = self.pauseButton.frame.size;
    self.pauseButton.frame = NSMakeRect(left, NSMaxY(self.detail.frame) + gap,
                                        action.width, action.height);
    bottom = NSMaxY(self.pauseButton.frame);
  }
  NSSize size = NSMakeSize(width, bottom + inset);
  [owner setContentSize:size];
  self.frame = NSMakeRect(0, 0, size.width, size.height);
  if (self.updateAlignment) {
    self.updateAlignment();
  } else if (owner.visible && !NSIsEmptyRect(work)) {
    CGFloat x =
        MIN(NSMidX(previous) - size.width / 2, NSMaxX(work) - size.width);
    CGFloat originY = MIN(NSMinY(previous), NSMaxY(work) - size.height);
    [owner setFrameOrigin:NSMakePoint(MAX(NSMinX(work), x),
                                      MAX(NSMinY(work), originY))];
  }
}
@end

void WRDLayoutSharingBar(NSWindow* window,
                         NSButton* stop,
                         NSButton* alignment,
                         void (^updateAlignment)(),
                         CGFloat maxWidth) {
  WRDSharingBarView* bar = [[WRDSharingBarView alloc] initWithFrame:NSZeroRect];
  bar.alignment = alignment;
  bar.updateAlignment = updateAlignment;
  bar.maxWidth = maxWidth;
  bar.icon = [[NSImageView alloc] initWithFrame:NSZeroRect];
  bar.icon.image = SharingIcon();
  bar.icon.imageScaling = NSImageScaleProportionallyUpOrDown;
  bar.heading = [NSTextField wrappingLabelWithString:@""];
  bar.heading.font = [NSFont boldSystemFontOfSize:13];
  bar.detail = [NSTextField wrappingLabelWithString:@""];
  bar.detail.font = [NSFont systemFontOfSize:12];
  bar.detail.hidden = YES;
  bar.more = [NSButton buttonWithTitle:@""
                                target:bar
                                action:@selector(toggleDetails:)];
  bar.more.bezelStyle = NSBezelStyleRounded;
  bar.more.controlSize = NSControlSizeSmall;
  bar.more.font = [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
  bar.pauseButton = [NSButton buttonWithTitle:@""
                                       target:bar
                                       action:@selector(toggleInput:)];
  bar.pauseButton.bezelStyle = NSBezelStyleRounded;
  bar.stop = stop;
  stop.bezelStyle = NSBezelStyleRounded;
  stop.hasDestructiveAction = YES;
  stop.font = [NSFont boldSystemFontOfSize:NSFont.systemFontSize];
  [window.contentView addSubview:bar];
  if (alignment) {
    [bar addSubview:alignment];
  }
  for (NSView* view in @[ bar.icon, bar.heading, bar.detail, bar.more, bar.pauseButton, stop ]) {
    [bar addSubview:view];
  }
  [NSNotificationCenter.defaultCenter
      addObserver:bar
         selector:@selector(screenChanged:)
             name:NSApplicationDidChangeScreenParametersNotification
           object:nil];
  __weak WRDSharingBarView* weakBar = bar;
  loc::WatchMacLanguage(window.contentView, ^{
    [weakBar refresh];
  });
}
