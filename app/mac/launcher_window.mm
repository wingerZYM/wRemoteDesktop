#import "remote_desktop/app/mac/launcher_window.h"

#include <algorithm>
#include <cmath>

#include "remote_desktop/app/l10n/language.h"

namespace {
namespace loc = remote_desktop::l10n;
using loc::Id;

NSColor* Rgb(unsigned rgb) {
  return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.
                             green:((rgb >> 8) & 255) / 255.
                              blue:(rgb & 255) / 255.
                             alpha:1];
}

NSColor* Adaptive(unsigned light, unsigned dark) {
  return [NSColor
        colorWithName:nil
      dynamicProvider:^NSColor*(NSAppearance* appearance) {
        NSString* match = [appearance bestMatchFromAppearancesWithNames:@[
          NSAppearanceNameAqua, NSAppearanceNameDarkAqua
        ]];
        return Rgb([match isEqual:NSAppearanceNameDarkAqua] ? dark : light);
      }];
}

}  // namespace

@interface WRDLauncherContent : NSView
@property(nonatomic) BOOL host;
@end

@implementation WRDLauncherContent
@synthesize host = _host;
- (void)drawRect:(NSRect)dirty {
  [Adaptive(0xffffff, 0x192526) setFill];
  NSRectFill(dirty);
  if (self.host) {
    [Adaptive(0xf6f9f8, 0x202e2e) setFill];
    NSRectFill(NSMakeRect(0, 0, NSWidth(self.bounds), 40));
    [Adaptive(0xe0eae7, 0x324543) setFill];
    NSRectFill(NSMakeRect(0, 39, NSWidth(self.bounds), 1));
  }
  [remote_desktop::LauncherAccent() setFill];
  [[NSBezierPath
      bezierPathWithOvalInRect:NSMakeRect(17, self.host ? 60 : 20, 7, 7)] fill];
}
@end

@implementation WRDLauncherWindow {
  BOOL _host;
  NSTextField* _caption;
  NSTextField* _version;
  NSTitlebarAccessoryViewController* _identity;
}
- (instancetype)initForHost:(BOOL)host {
  self = [super
      initWithContentRect:NSMakeRect(0, 0, 482, host ? 174 : 134)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                          NSWindowStyleMaskMiniaturizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  if (self) {
    _host = host;
    self.releasedWhenClosed = NO;
    self.titleVisibility = NSWindowTitleHidden;
    self.titlebarAppearsTransparent = YES;
    self.backgroundColor = Adaptive(0xf6f9f8, 0x202e2e);
    WRDLauncherContent* body =
        [[WRDLauncherContent alloc] initWithFrame:self.contentView.bounds];
    body.host = host;
    self.contentView = body;

    static constexpr unsigned char icon[] = {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc++26-extensions"
#embed "../../host/assets/assist.png"
#pragma clang diagnostic pop
    };
    NSImageView* mark = [NSImageView
        imageViewWithImage:[[NSImage alloc]
                               initWithData:[NSData
                                                dataWithBytes:icon
                                                       length:sizeof(icon)]]];
    mark.frame = NSMakeRect(4, 5, 18, 18);
    _caption = [NSTextField labelWithString:@""];
    _caption.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    _version = [NSTextField labelWithString:@"v" WRD_DISPLAY_VERSION];
    _version.font = [NSFont systemFontOfSize:11];
    _version.textColor = NSColor.secondaryLabelColor;
    _identity = [[NSTitlebarAccessoryViewController alloc] init];
    _identity.layoutAttribute = NSLayoutAttributeLeft;
    _identity.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 220, 28)];
    for (NSView* v in @[ mark, _caption, _version ]) {
      [_identity.view addSubview:v];
    }
    [self refreshTitle];
    [self addTitlebarAccessoryViewController:_identity];
  }
  return self;
}
- (void)refreshTitle {
  self.title =
      @(loc::WindowTitle(_host ? Id::kHostTitle : Id::kViewerTitle).c_str());
  _caption.stringValue =
      @(loc::Tr(_host ? Id::kHostCaption : Id::kViewerCaption));
  [_caption sizeToFit];
  [_version sizeToFit];
  [_caption setFrameOrigin:NSMakePoint(
                               29, floor((28 - NSHeight(_caption.frame)) / 2))];
  [_version
      setFrameOrigin:NSMakePoint(NSMaxX(_caption.frame) + 6,
                                 floor((28 - NSHeight(_version.frame)) / 2))];
  [_identity.view setFrameSize:NSMakeSize(NSMaxX(_version.frame) + 4, 28)];
}
@end

// Keep NSButton's target/action, accessibility, focus and key equivalents.
// Drawing the fill explicitly also preserves the main action in inactive
// windows.
@interface WRDLauncherButton : NSButton
@property(nonatomic) BOOL primary;
@end
@implementation WRDLauncherButton
@synthesize primary = _primary;
- (void)drawRect:(NSRect)dirty {
  NSColor* ink = self.enabled ? remote_desktop::LauncherAccent()
                              : NSColor.disabledControlTextColor;
  if (self.primary) {
    NSColor* fill = !self.enabled      ? Adaptive(0xdde8e5, 0x31423f)
                    : self.highlighted ? Rgb(0x054448)
                                       : Rgb(0x075b60);
    [fill setFill];
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:6
                                     yRadius:6] fill];
    if (self.enabled) {
      ink = NSColor.whiteColor;
    }
  } else if (self.highlighted) {
    [NSColor.quaternaryLabelColor setFill];
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:4
                                     yRadius:4] fill];
  }
  NSDictionary* attributes =
      @{NSFontAttributeName : self.font, NSForegroundColorAttributeName : ink};
  NSSize size = [self.title sizeWithAttributes:attributes];
  CGFloat x = self.alignment == NSTextAlignmentLeft ? 0
              : self.alignment == NSTextAlignmentRight
                  ? NSWidth(self.bounds) - size.width
                  : (NSWidth(self.bounds) - size.width) / 2;
  [self.title drawAtPoint:NSMakePoint(
                              floor(x),
                              floor((NSHeight(self.bounds) - size.height) / 2))
           withAttributes:attributes];
}
- (NSRect)focusRingMaskBounds {
  return self.bounds;
}
- (void)drawFocusRingMask {
  [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:6
                                   yRadius:6] fill];
}
@end

namespace remote_desktop {
NSColor* LauncherAccent() {
  return Adaptive(0x075b60, 0x84dccc);
}
NSButton* LauncherButton(NSString* title, id target, SEL action, bool primary) {
  auto* button = [[WRDLauncherButton alloc] initWithFrame:NSZeroRect];
  button.primary = primary;
  button.title = title;
  button.target = target;
  button.action = action;
  button.bordered = NO;
  button.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
  button.alignment = NSTextAlignmentCenter;
  return button;
}
CGFloat LauncherButtonWidth(NSButton* button) {
  return std::max<CGFloat>(
      54, ceil([button.title
                   sizeWithAttributes:@{NSFontAttributeName : button.font}]
                   .width) +
              24);
}
void StyleLauncherStatus(NSTextField* label) {
  label.font = [NSFont systemFontOfSize:12];
  label.textColor = NSColor.secondaryLabelColor;
}
}  // namespace remote_desktop
