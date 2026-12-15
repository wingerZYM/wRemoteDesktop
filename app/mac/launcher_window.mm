#import "remote_desktop/app/mac/launcher_window.h"

#include <cmath>

namespace {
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

NSBezierPath* Rounded(NSRect rect, CGFloat radius) {
  return [NSBezierPath bezierPathWithRoundedRect:rect
                                         xRadius:radius
                                         yRadius:radius];
}

// A resolution-independent pair of devices and an authorization or input
// symbol.
void DrawDevices(NSRect band, bool host) {
  NSColor* accent = remote_desktop::LauncherAccent(host);
  [[accent colorWithAlphaComponent:0.12] setFill];
  for (CGFloat x = 10; x < NSWidth(band); x += 11) {
    for (CGFloat y = NSMinY(band) + 9; y < NSMaxY(band); y += 11) {
      [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x, y, 2, 2)] fill];
    }
  }
  CGFloat x = NSMidX(band);
  CGFloat y = NSMidY(band);
  [accent setFill];
  for (NSInteger i = -3; i <= 3; ++i) {
    [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x + i * 5, y, 2.5, 2.5)]
        fill];
  }
}
}  // namespace

@interface WRDCard : NSView
@property(nonatomic) BOOL host;
@end

@implementation WRDCard
@synthesize host = _host;
- (void)drawRect:(NSRect)dirty {
  NSBezierPath* shape = Rounded(NSInsetRect(self.bounds, .5, .5), 14);
  [Adaptive(0xffffff, 0x242730) setFill];
  [shape fill];
  [NSGraphicsContext saveGraphicsState];
  [shape addClip];
  NSRect band =
      NSMakeRect(0, NSHeight(self.bounds) - 101, NSWidth(self.bounds), 101);
  [(self.host ? Adaptive(0xeef2ff, 0x212d47)
              : Adaptive(0xe6f7f3, 0x133834)) setFill];
  NSRectFill(band);
  DrawDevices(band, self.host);
  [NSGraphicsContext restoreGraphicsState];
  [Adaptive(0xdce2ee, 0x424957) setStroke];
  [shape stroke];
}
@end

@implementation WRDLauncherWindow {
  NSTextField* _state;
}
- (instancetype)init {
  self = [super
      initWithContentRect:NSMakeRect(0, 0, 800, 432)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                          NSWindowStyleMaskMiniaturizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  if (self) {
    self.releasedWhenClosed = NO;
    self.title = @"wRemoteDesktop";
    self.titleVisibility = NSWindowTitleHidden;
    self.titlebarAppearsTransparent = YES;
    self.backgroundColor = Adaptive(0xf6f8fc, 0x191c24);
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

    auto* caption = [NSTextField labelWithString:@"wRemoteDesktop"];
    caption.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    [caption sizeToFit];
    [caption setFrameOrigin:NSMakePoint(
                                28, floor((28 - NSHeight(caption.frame)) / 2))];
    auto* version = [NSTextField labelWithString:@"v" WRD_DISPLAY_VERSION];
    version.font = [NSFont systemFontOfSize:11];
    version.textColor = NSColor.secondaryLabelColor;
    [version sizeToFit];
    [version
        setFrameOrigin:NSMakePoint(NSMaxX(caption.frame) + 7,
                                   floor((28 - NSHeight(version.frame)) / 2))];
    auto* identity = [[NSTitlebarAccessoryViewController alloc] init];
    identity.layoutAttribute = NSLayoutAttributeLeft;
    identity.view = [[NSView alloc]
        initWithFrame:NSMakeRect(0, 0, NSMaxX(version.frame) + 5, 28)];
    for (NSView* v in @[ mark, caption, version ]) {
      [identity.view addSubview:v];
    }
    [self addTitlebarAccessoryViewController:identity];

    auto* state = [[NSTitlebarAccessoryViewController alloc] init];
    state.layoutAttribute = NSLayoutAttributeRight;
    state.view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 260, 28)];
    _state = [NSTextField labelWithString:@""];
    _state.frame = NSMakeRect(0, 6, 242, 17);
    _state.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    _state.textColor = NSColor.secondaryLabelColor;
    _state.alignment = NSTextAlignmentRight;
    [state.view addSubview:_state];
    [self addTitlebarAccessoryViewController:state];
  }
  return self;
}
- (void)setSessionStatus:(NSString*)status {
  _state.stringValue = status;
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
  NSColor* ink = self.enabled ? remote_desktop::LauncherAccent(!self.primary)
                              : NSColor.disabledControlTextColor;
  if (self.primary) {
    NSColor* fill = !self.enabled      ? Adaptive(0xe9edf5, 0x363c49)
                    : self.highlighted ? Rgb(0x264bbf)
                                       : Rgb(0x305cdb);
    [fill setFill];
    [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:6
                                     yRadius:6] fill];
    if (self.enabled) {
      ink = NSColor.whiteColor;
    }
  } else {
    [[ink colorWithAlphaComponent:self.highlighted ? .18 : .04] setFill];
    NSBezierPath* outline = Rounded(NSInsetRect(self.bounds, .5, .5), 7);
    [outline fill];
    [[ink colorWithAlphaComponent:.42] setStroke];
    [outline stroke];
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
NSColor* LauncherAccent(bool host) {
  return host ? Adaptive(0x305cdb, 0x99b6ff) : Adaptive(0x087e71, 0x77dccc);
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

NSView* LauncherCard(NSRect rect, bool host) {
  auto* card = [[WRDCard alloc] initWithFrame:rect];
  card.host = host;
  CGFloat x = NSWidth(rect) / 2;
  CGFloat y = NSHeight(rect) - 50;
  CGFloat device = x + (host ? -62 : 62);
  auto symbol = ^(NSString* name, CGFloat cx, CGFloat cy, CGFloat size) {
    NSImage* image = [NSImage imageWithSystemSymbolName:name
                               accessibilityDescription:nil];
    if (!image) {
      return;
    }
    auto* view = [NSImageView imageViewWithImage:image];
    view.frame = NSMakeRect(cx - size / 2, cy - size / 2, size, size);
    view.imageScaling = NSImageScaleProportionallyUpOrDown;
    view.contentTintColor = LauncherAccent(host);
    [card addSubview:view];
  };
  symbol(@"display", device, y, 73);
  symbol(host ? @"key" : @"laptopcomputer", x * 2 - device, y, host ? 43 : 75);
  symbol(host ? @"lock.shield" : @"cursorarrow", device + 31, y - 17, 19);
  return card;
}
}  // namespace remote_desktop
