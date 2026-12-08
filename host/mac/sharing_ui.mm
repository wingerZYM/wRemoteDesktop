#import "remote_desktop/host/mac/sharing_ui.h"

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
  alert.informativeText = @(Tr(Id::kConsentDetail));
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

void WRDLayoutSharingBar(NSWindow* window, NSButton* stop, NSButton* alignment) {
  window.title = @(Tr(Id::kSharingTitle));
  NSImageView* icon = [[NSImageView alloc] initWithFrame:NSZeroRect];
  icon.image = SharingIcon();
  icon.imageScaling = NSImageScaleProportionallyUpOrDown;
  [icon.widthAnchor constraintEqualToConstant:32].active = YES;
  [icon.heightAnchor constraintEqualToConstant:32].active = YES;
  NSTextField* heading = [NSTextField labelWithString:@(Tr(Id::kSharingHeading))];
  heading.font = [NSFont boldSystemFontOfSize:13];
  NSTextField* body = [NSTextField labelWithString:@(Tr(Id::kSharingDetail))];
  body.font = [NSFont systemFontOfSize:12];
  NSStackView* copy = [NSStackView stackViewWithViews:@[ heading, body ]];
  copy.orientation = NSUserInterfaceLayoutOrientationVertical;
  copy.alignment = NSLayoutAttributeLeading;
  copy.spacing = 3;

  stop.title = @(Tr(Id::kStopSharing));
  stop.bezelStyle = NSBezelStyleRounded;
  stop.hasDestructiveAction = YES;
  stop.font = [NSFont boldSystemFontOfSize:NSFont.systemFontSize];
  NSStackView* row = [NSStackView stackViewWithViews:@[ icon, copy, stop ]];
  if (alignment)
    [row insertArrangedSubview:alignment atIndex:0];
  row.spacing = 12;
  row.edgeInsets = NSEdgeInsetsMake(7, 12, 7, 12);
  row.alignment = NSLayoutAttributeCenterY;
  [window.contentView addSubview:row];
  __weak NSWindow* owner = window;
  loc::WatchMacLanguage(window.contentView, ^{
    owner.title = @(Tr(Id::kSharingTitle));
    heading.stringValue = @(Tr(Id::kSharingHeading));
    body.stringValue = @(Tr(Id::kSharingDetail));
    stop.title = @(Tr(Id::kStopSharing));
    NSSize size = row.fittingSize;
    NSRect previous = owner.frame;
    [owner setContentSize:size];
    row.frame = NSMakeRect(0, 0, size.width, size.height);
    [owner.contentView setNeedsDisplay:YES];
    NSScreen* screen = owner.screen;
    if (owner.visible && screen &&
        !NSEqualSizes(previous.size, owner.frame.size)) {
      NSRect visible = screen.visibleFrame;
      NSRect frame = owner.frame;
      CGFloat x = MIN(NSMidX(previous) - NSWidth(frame) / 2,
                      NSMaxX(visible) - NSWidth(frame));
      CGFloat y = MIN(NSMinY(previous), NSMaxY(visible) - NSHeight(frame));
      [owner setFrameOrigin:NSMakePoint(MAX(NSMinX(visible), x),
                                        MAX(NSMinY(visible), y))];
    }
  });
}
