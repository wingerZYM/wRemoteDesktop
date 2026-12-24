#include <memory>

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/l10n/mac_language.h"
#import "remote_desktop/app/support/ui.h"

namespace ds = remote_desktop::diagnostics;
namespace sp = remote_desktop::support;
namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

@interface WRDSupportBackground : NSStackView
@end
@implementation WRDSupportBackground
- (void)drawRect:(NSRect)rect {
  [NSColor.windowBackgroundColor setFill];
  NSRectFill(rect);
  [super drawRect:rect];
}
@end

static NSColor* AboutColor(unsigned light, unsigned dark) {
  return [NSColor colorWithName:nil
                dynamicProvider:^NSColor*(NSAppearance* appearance) {
                  bool night = [[appearance bestMatchFromAppearancesWithNames:@[
                    NSAppearanceNameAqua, NSAppearanceNameDarkAqua
                  ]] isEqual:NSAppearanceNameDarkAqua];
                  unsigned rgb = night ? dark : light;
                  return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                                             green:((rgb >> 8) & 255) / 255.0
                                              blue:(rgb & 255) / 255.0
                                             alpha:1];
                }];
}
@interface WRDAboutSurface : NSView
@property(nonatomic) BOOL sidebar;
@property(nonatomic) BOOL privacy;
@property(nonatomic) BOOL connection;
@end
@implementation WRDAboutSurface
@synthesize sidebar = _sidebar, privacy = _privacy, connection = _connection;
- (BOOL)isFlipped {
  return YES;
}
- (void)drawRect:(NSRect)rect {
  [AboutColor(0xffffff, 0x202727) setFill];
  NSRectFill(self.bounds);
  if (self.sidebar) {
    [AboutColor(0xf4f8f7, 0x283333) setFill];
    NSRectFill(NSMakeRect(0, 0, 166, NSHeight(self.bounds) - 60));
  }
  if (self.privacy) {
    [AboutColor(0xf4f8f7, 0x283333) setFill];
    [[NSBezierPath
        bezierPathWithRoundedRect:NSMakeRect(24, 278, NSWidth(self.bounds) - 48,
                                             74)
                          xRadius:6
                          yRadius:6] fill];
  }
  if (self.connection) {
    [AboutColor(0xdce5e3, 0x435250) setFill];
    for (int y : {200, 454}) {
      NSRectFill(NSMakeRect(24, y, NSWidth(self.bounds) - 48, 1));
    }
  }
  [AboutColor(0xdce5e3, 0x435250) setFill];
  NSRectFill(
      NSMakeRect(0, NSHeight(self.bounds) - 60, NSWidth(self.bounds), 1));
}
@end

@interface WRDAboutButton : NSButton
@property(nonatomic) NSInteger kind;  // 0: link, 1: license card, 2: primary.
@property(nonatomic, copy) NSString* symbol;
@property(nonatomic, copy) NSString* subtitle;
@property(nonatomic) BOOL selected;
@end
@implementation WRDAboutButton
@synthesize kind = _kind;
@synthesize symbol = _symbol;
@synthesize subtitle = _subtitle, selected = _selected;
- (BOOL)isFlipped {
  return YES;
}
- (void)drawRect:(NSRect)rect {
  NSColor* ink = AboutColor(0x126066, 0x92d5ce);
  if (self.kind == 2 || self.kind == 1 || self.kind == 3 || self.selected ||
      self.highlighted) {
    [(self.kind == 2                        ? AboutColor(0x126066, 0x92d5ce)
      : (self.highlighted || self.selected) ? AboutColor(0xe9f2f0, 0x344643)
                                            : AboutColor(0xf4f8f7, 0x283333))
        setFill];
    auto* path =
        [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, .5, .5)
                                        xRadius:6
                                        yRadius:6];
    [path fill];
    if (self.kind == 1 || self.kind == 3) {
      [AboutColor(0xdce5e3, 0x435250) setStroke];
      [path stroke];
    }
  }
  if (self.kind == 2) {
    ink = AboutColor(0xffffff, 0x153735);
  }
  if (self.kind == 1 || self.kind == 3 || (self.kind == 4 && !self.selected)) {
    ink = AboutColor(0x213c3e, 0xe3eeec);
  }
  NSDictionary* attributes =
      @{NSFontAttributeName : self.font, NSForegroundColorAttributeName : ink};
  NSSize size = [self.title sizeWithAttributes:attributes];
  CGFloat x = self.kind == 2 || self.kind == 3
                  ? floor((NSWidth(self.bounds) - size.width) / 2)
              : self.kind == 1 ? 38
              : self.kind == 4 ? 10
              : self.symbol    ? 22
                               : 0;
  [self.title
         drawAtPoint:NSMakePoint(
                         x,
                         self.kind == 4
                             ? 9
                             : floor((NSHeight(self.bounds) - size.height) / 2))
      withAttributes:attributes];
  if (self.kind == 4 && self.subtitle) {
    [self.subtitle drawInRect:NSMakeRect(10, 34, NSWidth(self.bounds) - 16, 28)
               withAttributes:@{
                 NSFontAttributeName : [NSFont systemFontOfSize:11],
                 NSForegroundColorAttributeName : AboutColor(0x627679, 0xa4b9b7)
               }];
  }
  if (self.symbol) {
    NSImage* image = [[NSImage imageWithSystemSymbolName:self.symbol
                                accessibilityDescription:nil] copy];
    // Drawing as a template via an image view is unnecessary for these small,
    // static glyphs; tint a private copy to match the link/card text.
    [image lockFocus];
    [ink setFill];
    NSRectFillUsingOperation(
        NSMakeRect(0, 0, image.size.width, image.size.height),
        NSCompositingOperationSourceAtop);
    [image unlockFocus];
    [image
        drawInRect:NSMakeRect(self.kind == 1 ? 13 : 0,
                              floor((NSHeight(self.bounds) - 16) / 2), 16, 16)];
  }
  if (self.kind == 1) {
    [@"›" drawAtPoint:NSMakePoint(NSWidth(self.bounds) - 25,
                                  floor((NSHeight(self.bounds) - 22) / 2))
        withAttributes:@{
          NSFontAttributeName : [NSFont systemFontOfSize:20],
          NSForegroundColorAttributeName : ink
        }];
  }
}
- (NSRect)focusRingMaskBounds {
  return self.bounds;
}
- (void)drawFocusRingMask {
  [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:6
                                   yRadius:6] fill];
}
@end

@interface WRDSupportWindow : NSWindowController <NSWindowDelegate>
- (instancetype)initWithPage:(sp::Page)page;
- (void)refresh;
@end

static NSMutableSet<WRDSupportWindow*>* SupportWindows() {
  static NSMutableSet<WRDSupportWindow*>* windows = [NSMutableSet new];
  return windows;
}

@implementation WRDSupportWindow {
  sp::Page _page;
  NSMutableDictionary<NSNumber*, NSView*>* _supportViews;
  NSArray<NSButton*>* _nav;
  NSScrollView* _scroll;
  NSButton* _disclosure;
  NSInteger _selected;
  Id _statusMessage;
  BOOL _expanded;
  NSMutableDictionary<NSNumber*, NSTextField*>* _aboutLabels;
  NSTextView* _text;
  NSTextField* _search;
  NSPopUpButton* _notices;
  NSButton* _session;
  NSButton* _events;
  NSButton* _save;
  NSTextField* _status;
  NSMutableArray<NSButton*>* _buttons;
  NSTimer* _timer;
  ds::Snapshot _snapshot;
  ds::Bundle _bundle;
  std::unique_ptr<sp::ExportJob> _job;
  std::string _content;
}
- (NSButton*)button:(Id)label action:(SEL)action inStack:(NSStackView*)stack {
  NSButton* b = [NSButton buttonWithTitle:@(Tr(label))
                                   target:self
                                   action:action];
  b.tag = static_cast<NSInteger>(label);
  [_buttons addObject:b];
  [stack addArrangedSubview:b];
  return b;
}
- (void)buildAbout {
  auto* view =
      [[WRDAboutSurface alloc] initWithFrame:NSMakeRect(0, 0, 480, 418)];
  self.window.contentView = view;
  self.window.styleMask &= ~NSWindowStyleMaskResizable;
  self.window.contentMinSize = NSMakeSize(480, 418);
  [self.window setContentSize:NSMakeSize(480, 418)];
  _aboutLabels = [NSMutableDictionary new];
  auto label = [&](NSInteger tag, NSString* value, NSRect rect, CGFloat size,
                   bool muted) {
    auto* text = [NSTextField labelWithString:value];
    text.frame = rect;
    text.font = [NSFont systemFontOfSize:size weight:NSFontWeightRegular];
    text.textColor =
        muted ? AboutColor(0x627679, 0xa4b9b7) : AboutColor(0x213c3e, 0xe3eeec);
    text.selectable = YES;
    [view addSubview:text];
    _aboutLabels[@(tag)] = text;
    return text;
  };
  auto* icon = [NSImageView imageViewWithImage:NSApp.applicationIconImage];
  icon.frame = NSMakeRect(28, 24, 56, 56);
  [view addSubview:icon];
  auto* title =
      label(-1, @"wRemoteDesktop", NSMakeRect(100, 27, 352, 30), 22, false);
  title.font = [NSFont systemFontOfSize:22 weight:NSFontWeightMedium];
  label(static_cast<NSInteger>(Id::kAboutTagline), @(Tr(Id::kAboutTagline)),
        NSMakeRect(100, 63, 352, 20), 12, true);
  label(-2, @(sp::AboutVersion().c_str()), NSMakeRect(28, 103, 116, 22), 14,
        false)
      .textColor = AboutColor(0x126066, 0x92d5ce);
  label(-3, @(sp::AboutPlatform().c_str()), NSMakeRect(151, 106, 301, 20), 12,
        true);
  label(-4, @"© 2026 wingerZYM", NSMakeRect(28, 174, 424, 20), 13, false);
  label(static_cast<NSInteger>(Id::kLicenseSummary), @(Tr(Id::kLicenseSummary)),
        NSMakeRect(28, 199, 424, 42), 12, true);
  auto button = [&](Id id, SEL action, NSRect rect, NSInteger kind,
                    NSString* symbol) {
    auto* b = [[WRDAboutButton alloc] initWithFrame:rect];
    b.title = @(Tr(id));
    b.font = [NSFont systemFontOfSize:12];
    b.tag = static_cast<NSInteger>(id);
    b.kind = kind;
    b.symbol = symbol;
    b.bordered = NO;
    b.target = self;
    b.action = action;
    [_buttons addObject:b];
    [view addSubview:b];
    return b;
  };
  button(Id::kCopyVersion, @selector(copySummary:),
         NSMakeRect(28, 129, 230, 26), 0, @"doc.on.doc");
  button(Id::kOpenSource, @selector(licenses:), NSMakeRect(28, 252, 424, 48), 1,
         @"doc.text");
  button(Id::kProjectHome, @selector(project:), NSMakeRect(28, 314, 128, 26), 0,
         nil);
  button(Id::kReleases, @selector(releases:), NSMakeRect(176, 314, 128, 26), 0,
         nil);
  auto* close = button(Id::kCloseWindow, @selector(close:),
                       NSMakeRect(404, 371, 56, 34), 2, nil);
  close.keyEquivalent = @"\e";
  __weak WRDSupportWindow* weakSelf = self;
  loc::WatchMacLanguage(view, ^{
    [weakSelf refresh];
  });
  [self refresh];
  [self.window center];
}

- (instancetype)initWithPage:(sp::Page)page {
  CGFloat width = 680;
  CGFloat height = 570;
  NSWindow* window = [[NSWindow alloc]
      initWithContentRect:NSMakeRect(0, 0, width, height)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                          NSWindowStyleMaskResizable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  self = [super initWithWindow:window];
  if (!self) {
    return nil;
  }
  _page = page;
  _snapshot = ds::Read();
  _buttons = [NSMutableArray new];
  window.delegate = self;
  window.releasedWhenClosed = NO;
  if (page == sp::Page::kAbout) {
    [self buildAbout];
    return self;
  }
  [self buildSupport];
  return self;
}
- (NSTextField*)supportLabel:(NSInteger)key
                        size:(CGFloat)size
                       muted:(BOOL)muted {
  auto* label = [NSTextField labelWithString:@""];
  label.font = [NSFont systemFontOfSize:size];
  label.textColor =
      muted ? AboutColor(0x627679, 0xa4b9b7) : AboutColor(0x213c3e, 0xe3eeec);
  label.selectable = YES;
  label.lineBreakMode = NSLineBreakByWordWrapping;
  label.maximumNumberOfLines = 0;
  [self.window.contentView addSubview:label];
  _supportViews[@(key)] = label;
  return label;
}
- (NSButton*)supportButton:(NSInteger)key
                     label:(Id)label
                    action:(SEL)action
                      kind:(NSInteger)kind {
  auto* b = [[WRDAboutButton alloc] initWithFrame:NSZeroRect];
  b.kind = kind;
  b.title = @(Tr(label));
  b.font = [NSFont systemFontOfSize:12];
  b.bordered = NO;
  b.target = self;
  b.action = action;
  b.tag = static_cast<NSInteger>(label);
  [self.window.contentView addSubview:b];
  _supportViews[@(key)] = b;
  [_buttons addObject:b];
  return b;
}
- (void)buildSupport {
  auto* root = [[WRDAboutSurface alloc]
      initWithFrame:NSMakeRect(0, 0, _page == sp::Page::kLicenses ? 680 : 560,
                               _page == sp::Page::kConnection ? 560
                               : _page == sp::Page::kLicenses ? 570
                                                              : 470)];
  const NSSize initialSize = root.frame.size;
  root.sidebar = _page == sp::Page::kLicenses;
  root.privacy = _page == sp::Page::kDiagnostics;
  root.connection = _page == sp::Page::kConnection;
  self.window.contentView = root;
  _supportViews = [NSMutableDictionary new];
  self.window.contentMinSize = initialSize;
  [self.window setContentSize:initialSize];
  [self supportLabel:34 size:15 muted:NO].textColor =
      AboutColor(0x126066, 0x92d5ce);
  [self supportLabel:35 size:12 muted:YES];
  _status = [self supportLabel:22 size:11 muted:YES];
  if (_page == sp::Page::kLicenses) {
    [self supportButton:44
                  label:Id::kBackAbout
                 action:@selector(about:)
                   kind:0];
    NSMutableArray* nav = [NSMutableArray new];
    int i = 0;
    for (Id label : {Id::kOwnLicense, Id::kThirdPartyLicense, Id::kRustNav}) {
      auto* b = [self supportButton:(i == 0 ? 17 : 29 + i)
                              label:label
                             action:@selector(selection:)
                               kind:4];
      [nav addObject:b];
      ++i;
    }
    _nav = nav;
    _search = [[NSSearchField alloc] initWithFrame:NSZeroRect];
    _search.target = self;
    _search.action = @selector(find:);
    [root addSubview:_search];
    _supportViews[@18] = _search;
    [self setStatus:Id::kOfflineAvailable];
  } else if (_page == sp::Page::kConnection) {
    [self supportLabel:36 size:12 muted:YES];
    [self supportLabel:37 size:12 muted:YES];
    for (int i = 0; i < 9; ++i) {
      [self supportLabel:100 + i * 3 size:12 muted:YES];
      [self supportLabel:101 + i * 3 size:13 muted:NO];
      [self supportLabel:102 + i * 3 size:11 muted:YES];
    }
    [self supportButton:11
                  label:Id::kCopySummary
                 action:@selector(copySummary:)
                   kind:0];
  } else {
    int i = 0;
    for (Id id :
         {Id::kDiagnosticBasic, Id::kIncludeSession, Id::kIncludeEvents}) {
      auto* b = [NSButton checkboxWithTitle:@(Tr(id))
                                     target:self
                                     action:@selector(selection:)];
      b.tag = static_cast<NSInteger>(id);
      b.font = [NSFont systemFontOfSize:13];
      b.state = NSControlStateValueOn;
      if (i == 0) {
        b.enabled = NO;
      }
      if (i == 1) {
        _session = b;
        b.enabled = _snapshot.has_session;
      }
      if (i == 2) {
        _events = b;
      }
      [root addSubview:b];
      _supportViews[@(50 + i)] = b;
      [_buttons addObject:b];
      [self supportLabel:40 + i size:12 muted:YES];
      ++i;
    }
    [self supportLabel:38 size:12 muted:YES];
    [self supportLabel:39 size:11 muted:YES];
    [self setStatus:Id::kDiagnosticLimit];
  }
  if (_page != sp::Page::kLicenses) {
    _disclosure = [self
        supportButton:32
                label:_page == sp::Page::kConnection ? Id::kMoreInformation
                                                     : Id::kPreviewExport
               action:@selector(toggleDetails:)
                 kind:0];
  }
  _scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
  _scroll.hasVerticalScroller = YES;
  _scroll.borderType = NSNoBorder;
  _scroll.drawsBackground = NO;
  _text = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 450, 100)];
  _text.editable = NO;
  _text.selectable = YES;
  _text.richText = NO;
  _text.font = [NSFont systemFontOfSize:12];
  _text.textColor = AboutColor(0x213c3e, 0xe3eeec);
  _text.backgroundColor = AboutColor(0xffffff, 0x202727);
  _text.textContainerInset = NSMakeSize(2, 4);
  _text.autoresizingMask = NSViewWidthSizable;
  _text.horizontallyResizable = NO;
  _text.verticallyResizable = YES;
  _text.maxSize = NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
  _text.textContainer.widthTracksTextView = YES;
  _scroll.documentView = _text;
  [root addSubview:_scroll];
  _save = [self
      supportButton:12
              label:_page == sp::Page::kConnection ? Id::kExportDiagnostics
                    : _page == sp::Page::kLicenses ? Id::kExportNotices
                                                   : Id::kSaveDiagnostics
             action:_page == sp::Page::kConnection ? @selector(diagnostics:)
                                                   : @selector(save:)
               kind:_page == sp::Page::kDiagnostics ? 2 : 3];
  auto* close =
      [self supportButton:13
                    label:_page == sp::Page::kDiagnostics ? Id::kCancel
                                                          : Id::kCloseWindow
                   action:@selector(close:)
                     kind:_page == sp::Page::kDiagnostics ? 3 : 2];
  close.keyEquivalent = @"\e";
  __weak WRDSupportWindow* weakSelf = self;
  loc::WatchMacLanguage(root, ^{
    [weakSelf refresh];
  });
  _timer = [NSTimer
      scheduledTimerWithTimeInterval:1
                             repeats:YES
                               block:^(NSTimer*) {
                                 WRDSupportWindow* w = weakSelf;
                                 if (w && (w->_page == sp::Page::kConnection ||
                                           (w->_job && w->_job->ready()))) {
                                   [w refresh];
                                 }
                               }];
  [self refresh];
  [self layoutSupport];
  [self.window center];
}
- (void)layoutSupport {
  if (_page == sp::Page::kAbout || !_save) {
    return;
  }
  CGFloat width = NSWidth(self.window.contentView.bounds),
          height = NSHeight(self.window.contentView.bounds);
  auto move = [&](NSInteger key, CGFloat x, CGFloat y, CGFloat w, CGFloat h) {
    _supportViews[@(key)].frame = NSMakeRect(x, y, MAX(1, w), MAX(1, h));
  };
  if (_page == sp::Page::kLicenses) {
    move(44, 12, 12, 142, 28);
    for (int i = 0; i < 3; ++i) {
      move(i == 0 ? 17 : 29 + i, 8, 52 + i * 68, 150, 62);
    }
    move(18, 182, 16, width - 198, 30);
    move(34, 182, 64, width - 198, 22);
    move(35, 182, 91, width - 198, 20);
    _scroll.frame = NSMakeRect(182, 125, width - 198, MAX(60, height - 197));
  } else if (_page == sp::Page::kConnection) {
    move(34, 24, 20, width - 200, 24);
    move(36, width - 160, 22, 136, 22);
    move(35, 24, 50, width - 48, 28);
    for (int i = 0; i < 9; ++i) {
      CGFloat y = i < 4 ? 84 + i * 28 : 242 + (i - 4) * 42;
      move(100 + i * 3, 24, y, 126, 28);
      move(101 + i * 3, 164, y, width - 188, 21);
      move(102 + i * 3, 164, y + 22, width - 188, 17);
    }
    move(37, 24, 208, width - 48, 24);
    move(32, 24, 462, width - 48, 28);
    _scroll.frame = NSMakeRect(24, 500, width - 48, MAX(60, height - 572));
  } else {
    move(34, 24, 20, width - 48, 24);
    move(35, 24, 48, width - 48, 32);
    for (int i = 0; i < 3; ++i) {
      move(50 + i, 24, 90 + i * 60, width - 48, 25);
      move(40 + i, 50, 119 + i * 60, width - 74, 30);
    }
    move(38, 36, 288, width - 72, 58);
    move(32, 24, 365, width - 48, 28);
    move(39, 24, 402, width - 48, 36);
    _scroll.frame = NSMakeRect(24, 446, width - 48, MAX(60, height - 518));
  }
  _text.frame = NSMakeRect(
      0, 0, NSWidth(_scroll.contentView.bounds),
      MAX(NSHeight(_text.frame), NSHeight(_scroll.contentView.bounds)));
  _text.textContainer.containerSize =
      NSMakeSize(NSWidth(_scroll.contentView.bounds), CGFLOAT_MAX);
  _scroll.hidden = _page != sp::Page::kLicenses && !_expanded;
  _supportViews[@39].hidden = !_expanded;
  auto measure = [&](NSInteger key) {
    auto* b = (NSButton*)_supportViews[@(key)];
    return MAX(72,
               ceil([b.title sizeWithAttributes:@{NSFontAttributeName : b.font}]
                        .width) +
                   26);
  };
  CGFloat save = measure(12), close = measure(13), y = height - 47;
  if (_page == sp::Page::kDiagnostics) {
    move(12, width - 20 - save, y, save, 34);
    move(13, width - 30 - save - close, y, close, 34);
  } else {
    move(13, width - 20 - close, y, close, 34);
    move(12, width - 30 - close - save, y, save, 34);
  }
  move(11, 20, y, 114, 34);
  move(22, 20, height - 52, width - save - close - 70, 42);
  _status.hidden = _page == sp::Page::kConnection;
  [self.window.contentView setNeedsDisplay:YES];
}
- (void)toggleDetails:(id)sender {
  _expanded = !_expanded;
  NSSize size = self.window.contentView.bounds.size;
  size.height = _page == sp::Page::kConnection ? (_expanded ? 780 : 560)
                                               : (_expanded ? 700 : 470);
  self.window.contentMinSize = NSMakeSize(560, size.height);
  [self.window setContentSize:size];
  [self refresh];
}
- (void)windowDidResize:(NSNotification*)notification {
  [self layoutSupport];
}
- (void)about:(id)sender {
  sp::ShowMacWindow(sp::Page::kAbout);
}

- (void)setStatus:(Id)message {
  _statusMessage = message;
  _status.stringValue = @(Tr(message));
}
- (void)refresh {
  if (_page != sp::Page::kConnection && _page != sp::Page::kAbout) {
    [self setStatus:_statusMessage];
  }
  self.window.title = @(sp::PageTitle(_page).c_str());
  for (NSButton* button in _buttons) {
    button.title = @(Tr(static_cast<Id>(button.tag)));
  }
  if (_page == sp::Page::kAbout) {
    _aboutLabels[@(static_cast<NSInteger>(Id::kAboutTagline))].stringValue =
        @(Tr(Id::kAboutTagline));
    _aboutLabels[@(static_cast<NSInteger>(Id::kLicenseSummary))].stringValue =
        @(Tr(Id::kLicenseSummary));
    _aboutLabels[@(-3)].stringValue = @(sp::AboutPlatform().c_str());
    for (NSButton* button in _buttons) {
      if (button.tag == static_cast<NSInteger>(Id::kProjectHome) ||
          button.tag == static_cast<NSInteger>(Id::kReleases)) {
        button.title = [button.title stringByAppendingString:@"  ↗"];
      }
      [button setNeedsDisplay:YES];
    }
    CGFloat nextX = 28;
    for (Id id : {Id::kProjectHome, Id::kReleases}) {
      for (NSButton* button in _buttons) {
        if (button.tag != static_cast<NSInteger>(id)) {
          continue;
        }
        CGFloat width =
            ceil([button.title
                     sizeWithAttributes:@{NSFontAttributeName : button.font}]
                     .width) +
            4;
        button.frame = NSMakeRect(nextX, 314, width, 26);
        nextX += width + 20;
      }
    }
    return;
  }
  _session.title = @(Tr(Id::kIncludeSession));
  _events.title = @(Tr(Id::kIncludeEvents));
  auto set = [&](NSInteger key, const std::string& value) {
    ((NSTextField*)_supportViews[@(key)]).stringValue = @(value.c_str());
  };
  if (_page == sp::Page::kConnection) {
    auto view = sp::PresentConnection(ds::Read());
    set(34, view.state);
    set(35, view.note);
    set(36, view.duration);
    set(37, Tr(Id::kVideoAcceleration));
    for (int i = 0; i < 9; ++i) {
      const auto& f = i < 4 ? view.network.at(i) : view.video.at(i - 4);
      set(100 + i * 3, f.label);
      set(101 + i * 3, f.value);
      set(102 + i * 3, f.detail);
    }
  } else if (_page == sp::Page::kLicenses) {
    set(34, sp::LicenseHeading(static_cast<int>(_selected)));
    set(35, Tr(Id::kEmbeddedNotices));
    _search.placeholderString = @(Tr(Id::kFindInNotices));
    for (NSInteger i = 0; i < 3; ++i) {
      auto* b = (WRDAboutButton*)_nav[i];
      b.selected = i == _selected;
      b.subtitle = i == 0
                       ? @"wRemoteDesktop"
                       : @(Tr(i == 1 ? Id::kThirdPartyHint : Id::kRustNavHint));
      [b setNeedsDisplay:YES];
    }
  } else {
    set(34, Tr(Id::kDiagnosticScope));
    set(35, Tr(Id::kDiagnosticLocalOnly));
    set(40, Tr(Id::kDiagnosticBasicHint));
    set(41, Tr(Id::kDiagnosticSessionHint));
    set(42, Tr(Id::kDiagnosticEventsHint));
    set(38, Tr(Id::kDiagnosticPrivacyCard));
  }
  if (_disclosure) {
    _disclosure.title =
        [NSString stringWithFormat:@"%@  %@", _expanded ? @"⌄" : @"›",
                                   @(Tr(_page == sp::Page::kConnection
                                            ? Id::kMoreInformation
                                            : Id::kPreviewExport))];
  }
  std::string text;
  if (_page == sp::Page::kConnection) {
    text = sp::ConnectionText(ds::Read());
  }
  if (_page == sp::Page::kLicenses) {
    text = sp::NoticeText(static_cast<int>(_selected));
  }
  if (_page == sp::Page::kDiagnostics) {
    _bundle = ds::MakeBundle(_snapshot, _session.state == NSControlStateValueOn,
                             _events.state == NSControlStateValueOn);
    text = _bundle.Preview();
    std::string names;
    for (const auto& item : _bundle.files) {
      if (!names.empty()) {
        names += "   ";
      }
      names += item.first;
    }
    names += "\n" + std::string(Tr(Id::kPreviewMatches));
    set(39, names);
  }
  if (_content != text) {
    _content = std::move(text);
    NSClipView* clip = _text.enclosingScrollView.contentView;
    NSPoint origin = clip.bounds.origin;
    _text.string = @(_content.c_str());
    [clip scrollToPoint:origin];
  }
  if (_job && _job->ready()) {
    [self setStatus:_job->result() ? Id::kArchiveSaved : Id::kArchiveFailed];
    _job.reset();
    _save.enabled = YES;
    _session.enabled = _snapshot.has_session;
    _events.enabled = YES;
  }
  [self layoutSupport];
}
- (void)selection:(id)sender {
  NSUInteger index = [_nav indexOfObject:sender];
  if (_page == sp::Page::kLicenses && index != NSNotFound) {
    _selected = index;
  }
  [self refresh];
}
- (void)find:(id)sender {
  NSString* needle = _search.stringValue;
  if (!needle.length) {
    return;
  }
  NSString* text = _text.string;
  NSUInteger offset = NSMaxRange(_text.selectedRange);
  if (offset > text.length) {
    offset = 0;
  }
  NSRange found =
      [text rangeOfString:needle
                  options:NSCaseInsensitiveSearch
                    range:NSMakeRange(offset, text.length - offset)];
  if (found.location == NSNotFound) {
    found = [text rangeOfString:needle options:NSCaseInsensitiveSearch];
  }
  if (found.location != NSNotFound) {
    [_text setSelectedRange:found];
    [_text scrollRangeToVisible:found];
  }
  [self setStatus:found.location == NSNotFound ? Id::kNoSearchMatch
                                               : Id::kSearchMatch];
}
- (void)copySummary:(id)sender {
  std::string text =
      _page == sp::Page::kAbout ? ds::VersionInfo(ds::Read().host) : _content;
  [NSPasteboard.generalPasteboard clearContents];
  [NSPasteboard.generalPasteboard setString:@(text.c_str())
                                    forType:NSPasteboardTypeString];
}
- (void)licenses:(id)sender {
  sp::ShowMacWindow(sp::Page::kLicenses);
}
- (void)diagnostics:(id)sender {
  sp::ShowMacWindow(sp::Page::kDiagnostics);
}
- (void)project:(id)sender {
  [NSWorkspace.sharedWorkspace
      openURL:[NSURL URLWithString:@(sp::ProjectUrl())]];
}
- (void)releases:(id)sender {
  [NSWorkspace.sharedWorkspace
      openURL:[NSURL URLWithString:@(sp::ReleasesUrl())]];
}
- (void)close:(id)sender {
  [self close];
}
- (void)save:(id)sender {
  if (_job) {
    return;
  }
  loc::ReloadLanguageForPrompt();
  if (_page == sp::Page::kLicenses) {
    _bundle = sp::LicenseBundle();
  }
  NSSavePanel* panel = [NSSavePanel savePanel];
  panel.title = @(Tr(_page == sp::Page::kLicenses ? Id::kExportNotices
                                                  : Id::kSaveDiagnostics));
  panel.nameFieldStringValue = _page == sp::Page::kLicenses
                                   ? @"wRD-licenses.zip"
                                   : @"wRD-diagnostics.zip";
  _save.enabled = NO;
  [panel
      beginSheetModalForWindow:self.window
             completionHandler:^(NSModalResponse response) {
               if (response == NSModalResponseOK && panel.URL.fileURL) {
                 self->_job = std::make_unique<sp::ExportJob>(
                     self->_bundle, base::FilePath(panel.URL.path.UTF8String));
                 [self setStatus:Id::kSavingArchive];
                 self->_session.enabled = NO;
                 self->_events.enabled = NO;
               } else {
                 self->_save.enabled = YES;
               }
             }];
}
- (void)windowWillClose:(NSNotification*)notification {
  [_timer invalidate];
  _timer = nil;
  [SupportWindows() removeObject:self];
}
@end

@interface WRDSupportActions : NSObject
- (void)perform:(NSMenuItem*)item;
@end
@implementation WRDSupportActions
- (void)perform:(NSMenuItem*)item {
  auto command = static_cast<sp::Command>(item.tag);
  if (command == sp::Command::kHelp || command == sp::Command::kFeedback) {
    [NSWorkspace.sharedWorkspace
        openURL:[NSURL URLWithString:@(command == sp::Command::kHelp
                                           ? sp::HelpUrl()
                                           : sp::FeedbackUrl())]];
  } else {
    sp::ShowMacWindow(command == sp::Command::kAbout ? sp::Page::kAbout
                      : command == sp::Command::kConnection
                          ? sp::Page::kConnection
                          : sp::Page::kDiagnostics);
  }
}
@end

namespace remote_desktop::support {
void ShowMacWindow(Page page) {
  loc::ReloadLanguageForPrompt();
  WRDSupportWindow* control = [[WRDSupportWindow alloc] initWithPage:page];
  [SupportWindows() addObject:control];
  [control showWindow:nil];
  [control.window makeKeyAndOrderFront:nil];
}
void InstallMacMenus(NSMenu* menu) {
  static WRDSupportActions* actions = [WRDSupportActions new];
  auto add = [&](NSMenu* target, Command command, Id label,
                 bool first = false) {
    NSMenuItem* item = [target itemWithTag:static_cast<NSInteger>(command)];
    if (!item) {
      item = [[NSMenuItem alloc] initWithTitle:@""
                                        action:@selector(perform:)
                                 keyEquivalent:@""];
      item.tag = static_cast<NSInteger>(command);
      item.target = actions;
      if (first) {
        [target insertItem:item atIndex:0];
      } else {
        [target addItem:item];
      }
    }
    item.title = @(Tr(label));
  };
  if (menu.numberOfItems) {
    add([menu itemAtIndex:0].submenu, Command::kAbout, Id::kAboutApp, true);
  }
  for (auto [tag, label] :
       {std::pair{2400, Id::kSessionMenu}, {2401, Id::kHelpMenu}}) {
    NSMenuItem* group = [menu itemWithTag:tag];
    if (!group) {
      group = [[NSMenuItem alloc] initWithTitle:@""
                                         action:nullptr
                                  keyEquivalent:@""];
      group.tag = tag;
      group.submenu = [NSMenu new];
      [menu addItem:group];
    }
    group.title = @(Tr(label));
    // AppKit displays the submenu title in the menu bar.
    group.submenu.title = group.title;
    if (tag == 2400) {
      add(group.submenu, Command::kConnection, Id::kConnectionInfo);
    } else {
      add(group.submenu, Command::kHelp, Id::kHelpDocs);
      add(group.submenu, Command::kFeedback, Id::kFeedback);
      add(group.submenu, Command::kDiagnostics, Id::kExportDiagnostics);
    }
  }
}
}  // namespace remote_desktop::support
