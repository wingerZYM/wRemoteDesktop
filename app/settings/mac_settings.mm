#import <AppKit/AppKit.h>

#include <cmath>

#include "remote_desktop/app/settings/presentation.h"
#include "remote_desktop/app/support/ui.h"

namespace prefs = remote_desktop::prefs;
using remote_desktop::l10n::Id;
using remote_desktop::l10n::Tr;

@interface WRDPreferencesController : NSWindowController <NSWindowDelegate>
@end

namespace {
WRDPreferencesController* __strong active;

constexpr CGFloat kWidth = 712, kHeight = 500;
constexpr CGFloat kSidebar = 154, kBodyWidth = 510, kRowHeight = 74;
constexpr NSInteger kPage = 3010, kField = 3050, kNote = 3070;

NSColor* Color(unsigned light, unsigned dark) {
  return [NSColor
        colorWithName:nil
      dynamicProvider:^NSColor*(NSAppearance* appearance) {
        NSString* mode = [appearance bestMatchFromAppearancesWithNames:@[
          NSAppearanceNameAqua, NSAppearanceNameDarkAqua
        ]];
        unsigned rgb = [mode isEqual:NSAppearanceNameDarkAqua] ? dark : light;
        return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.
                                   green:((rgb >> 8) & 255) / 255.
                                    blue:(rgb & 255) / 255.
                                   alpha:1];
      }];
}
NSColor* Ink() {
  return Color(0x132744, 0xe7eef9);
}
NSColor* Muted() {
  return Color(0x49607f, 0xadbed6);
}
NSColor* Line() {
  return Color(0xdde6f2, 0x3e4c60);
}
NSColor* Blue() {
  return Color(0x1e60cb, 0x92baff);
}

NSBezierPath* Rounded(NSRect rect, CGFloat radius) {
  return [NSBezierPath bezierPathWithRoundedRect:rect
                                         xRadius:radius
                                         yRadius:radius];
}

NSTextField* Label(NSView* parent,
                   NSString* text,
                   NSRect frame,
                   CGFloat size,
                   bool secondary = false) {
  auto* label = [NSTextField wrappingLabelWithString:text];
  label.font = [NSFont
      systemFontOfSize:size
                weight:secondary ? NSFontWeightRegular : NSFontWeightSemibold];
  label.textColor = secondary ? Muted() : Ink();
  label.frame = frame;
  [parent addSubview:label];
  return label;
}

void DrawBrand() {
  [Blue() setStroke];
  NSBezierPath* mark = Rounded(NSMakeRect(22, 17, 22, 15), 3);
  mark.lineWidth = 1.5;
  [mark moveToPoint:NSMakePoint(33, 32)];
  [mark lineToPoint:NSMakePoint(33, 36)];
  [mark moveToPoint:NSMakePoint(29, 36)];
  [mark lineToPoint:NSMakePoint(37, 36)];
  for (int direction : {-1, 1}) {
    CGFloat y = 24.5 - direction * 2;
    [mark moveToPoint:NSMakePoint(33 - direction * 6, y)];
    [mark lineToPoint:NSMakePoint(33 + direction * 6, y)];
    [mark lineToPoint:NSMakePoint(33 + direction * 3, y - direction * 3)];
  }
  [mark stroke];
}

void DrawVideoPageIcon(NSColor* ink) {
  // Match the outlined monitor and graph used by the Windows and GTK sidebars.
  NSBezierPath* icon = Rounded(NSMakeRect(12, 15, 16, 12), 1.5);
  icon.lineWidth = 1.45;
  icon.lineCapStyle = NSLineCapStyleRound;
  icon.lineJoinStyle = NSLineJoinStyleRound;
  [icon moveToPoint:NSMakePoint(15, 23)];
  [icon lineToPoint:NSMakePoint(18, 20)];
  [icon lineToPoint:NSMakePoint(21, 23)];
  [icon lineToPoint:NSMakePoint(23, 21)];
  [icon lineToPoint:NSMakePoint(25, 23)];
  [icon moveToPoint:NSMakePoint(20, 27)];
  [icon lineToPoint:NSMakePoint(20, 30)];
  [icon moveToPoint:NSMakePoint(16, 30)];
  [icon lineToPoint:NSMakePoint(24, 30)];
  [ink setStroke];
  [icon stroke];
}

void DrawPageIcon(Id page, NSColor* ink) {
  NSString* symbol;
  switch (page) {
    case Id::kGeneralPage:
      symbol = @"slider.horizontal.3";
      break;
    case Id::kVideoPage:
      DrawVideoPageIcon(ink);
      return;
    case Id::kPrivacyPage:
      symbol = @"checkmark.shield";
      break;
    case Id::kLivePage:
      symbol = @"arrow.left.arrow.right";
      break;
    default:
      return;
  }
  NSImage* icon = [NSImage imageWithSystemSymbolName:symbol
                            accessibilityDescription:nil];
  if (@available(macOS 12.0, *)) {
    auto* palette =
        [NSImageSymbolConfiguration configurationWithPaletteColors:@[ ink ]];
    icon = [icon imageWithSymbolConfiguration:palette];
  }
  [icon drawInRect:NSMakeRect(11, 13, 18, 18)
            fromRect:NSZeroRect
           operation:NSCompositingOperationSourceOver
            fraction:1
      respectFlipped:YES
               hints:nil];
}
}  // namespace

@interface WRDSettingsSurface : NSView
@property(nonatomic) NSUInteger rowCount;
@end

@implementation WRDSettingsSurface
@synthesize rowCount = _rowCount;
- (BOOL)isFlipped {
  return YES;
}
- (void)drawRect:(NSRect)rect {
  [Color(0xffffff, 0x202731) setFill];
  NSRectFill(self.bounds);
  [Color(0xf4f7fb, 0x252f3d) setFill];
  NSRectFill(NSMakeRect(0, 54, kSidebar, 382));
  [Line() setFill];
  NSRectFill(NSMakeRect(kSidebar - 1, 54, 1, 382));
  NSRectFill(NSMakeRect(182, 20, 1, 15));
  for (int y : {53, 436}) {
    NSRectFill(NSMakeRect(0, y, kWidth, 1));
  }
  for (NSUInteger i = 1; i < self.rowCount; ++i) {
    NSRectFill(NSMakeRect(178, 132 + i * kRowHeight, kBodyWidth, 1));
  }
  DrawBrand();
}
@end

// Native radio buttons keep their key-view and VoiceOver behavior. Only the
// sidebar selection and the footer's primary/secondary treatments are custom.
@interface WRDSettingsButton : NSButton
@property(nonatomic) BOOL primary;
@end

@implementation WRDSettingsButton
@synthesize primary = _primary;
- (BOOL)isFlipped {
  return YES;
}
- (void)drawRect:(NSRect)rect {
  NSColor* ink = Ink();
  CGFloat x = 0;
  const bool nav = self.tag >= kPage && self.tag < kPage + 4;
  const bool selected = nav && self.state == NSControlStateValueOn;
  if (nav) {
    if (selected || self.highlighted) {
      [Color(0xe0edfe, 0x334969) setFill];
      [Rounded(self.bounds, 7) fill];
    }
    if (selected) {
      ink = Blue();
      [ink setFill];
      [Rounded(NSMakeRect(0, 13, 3, 18), 1.5) fill];
    }
    DrawPageIcon(prefs::kPages.at(self.tag - kPage), ink);
    x = 37;
  } else if (self.primary) {
    [(self.enabled ? (self.highlighted ? Color(0x144698, 0x2551a0)
                                       : Color(0x1e60cb, 0x336cce))
                   : Color(0x87a9dc, 0x475c7d)) setFill];
    [Rounded(self.bounds, 6) fill];
    ink = NSColor.whiteColor;
  } else {
    auto* border = Rounded(NSInsetRect(self.bounds, .5, .5), 6);
    if (self.highlighted) {
      [Color(0xe7f0fc, 0x354052) setFill];
      [border fill];
    }
    [Line() setStroke];
    [border stroke];
  }
  NSFontWeight weight =
      selected || self.primary ? NSFontWeightSemibold : NSFontWeightRegular;
  auto styleFor = ^NSDictionary*(CGFloat size) {
    return @{
      NSFontAttributeName : [NSFont systemFontOfSize:size weight:weight],
      NSForegroundColorAttributeName : ink
    };
  };
  NSDictionary* style = styleFor(13);
  NSSize size = [self.title sizeWithAttributes:style];
  if (nav && x + size.width > NSWidth(self.bounds) - 5) {
    style = styleFor(12);
    size = [self.title sizeWithAttributes:style];
  }
  if (!nav) {
    x = std::floor((NSWidth(self.bounds) - size.width) / 2);
  }
  [self.title drawAtPoint:NSMakePoint(
                              x, std::floor(
                                     (NSHeight(self.bounds) - size.height) / 2))
           withAttributes:style];
}
- (NSRect)focusRingMaskBounds {
  return self.bounds;
}
- (void)drawFocusRingMask {
  [Rounded(self.bounds, 6) fill];
}
@end

@implementation WRDPreferencesController {
  prefs::Editor _editor;
  std::vector<prefs::Row> _rows;
  WRDSettingsSurface* _surface;
  NSMutableArray<NSView*>* _fields;
  NSTextField* _heading;
  NSTextField* _intro;
  NSTextField* _hint;
  NSButton* _apply;
  NSTimer* _timer;
  BOOL _saveFailed;
}

- (WRDSettingsButton*)button:(Id)title frame:(NSRect)frame action:(SEL)action {
  auto* b = [[WRDSettingsButton alloc] initWithFrame:frame];
  b.title = @(Tr(title));
  b.bordered = NO;
  b.target = self;
  b.action = action;
  [_surface addSubview:b];
  return b;
}

- (instancetype)init {
  auto* window = [[NSWindow alloc]
      initWithContentRect:NSMakeRect(0, 0, kWidth, kHeight)
                styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                  backing:NSBackingStoreBuffered
                    defer:NO];
  self = [super initWithWindow:window];
  if (!self) {
    return nil;
  }
  window.title = @(Tr(Id::kSettings));
  window.releasedWhenClosed = NO;
  window.delegate = self;
  [window center];
  _surface = [[WRDSettingsSurface alloc]
      initWithFrame:NSMakeRect(0, 0, kWidth, kHeight)];
  window.contentView = _surface;
  _fields = [NSMutableArray array];
  Label(_surface, @"wRemoteDesktop", NSMakeRect(56, 18, 124, 20), 13);
  Label(_surface, window.title, NSMakeRect(195, 18, 300, 20), 13);
  for (size_t i = 0; i < prefs::kPages.size(); ++i) {
    auto* page = [self button:prefs::kPages.at(i)
                        frame:NSMakeRect(10, 70 + 49 * i, 134, 44)
                       action:@selector(page:)];
    [page setButtonType:NSButtonTypeRadio];
    page.bordered = NO;
    page.tag = kPage + i;
    page.accessibilityLabel = page.title;
    if (i == 0) {
      page.state = NSControlStateValueOn;
      window.initialFirstResponder = page;
    }
  }
  _heading = Label(_surface, @"", NSMakeRect(178, 72, kBodyWidth, 28), 19);
  _intro = Label(_surface, @"", NSMakeRect(178, 102, kBodyWidth, 24), 12, true);
  _hint = Label(_surface, @"", NSMakeRect(18, 458, 495, 34), 12, true);
  auto* cancel = [self button:Id::kCancel
                        frame:NSMakeRect(534, 450, 75, 36)
                       action:@selector(cancel:)];
  cancel.tag = 2;
  cancel.keyEquivalent = @"\e";
  auto* apply = [self button:Id::kPrefApply
                       frame:NSMakeRect(618, 450, 75, 36)
                      action:@selector(apply:)];
  apply.primary = YES;
  apply.tag = 1;
  apply.keyEquivalent = @"\r";
  _apply = apply;
  [self fill];
  __weak WRDPreferencesController* weakSelf = self;
  _timer = [NSTimer
      scheduledTimerWithTimeInterval:0.6
                             repeats:YES
                               block:^(NSTimer* timer) {
                                 WRDPreferencesController* view = weakSelf;
                                 if (view &&
                                     (view->_editor.CheckWritable() ||
                                      (view->_editor.page == prefs::kLivePage &&
                                       prefs::DisplayRows(view->_editor) !=
                                           view->_rows))) {
                                   [view fill];
                                 }
                               }];
  return self;
}

- (void)updateHint {
  if (_editor.page != prefs::kLivePage &&
      (_saveFailed || !_editor.writable())) {
    _hint.stringValue = @(_editor.Hint().c_str());
  } else {
    _hint.stringValue =
        @(Tr(_editor.dirty() ? Id::kPrefDraft : Id::kPrefLocal));
  }
  _apply.enabled =
      _editor.page != prefs::kLivePage && _editor.writable() && _editor.dirty();
}

- (void)fill {
  NSInteger focus = -1;
  for (NSView* field in _fields) {
    if (field == self.window.firstResponder) {
      focus = field.tag;
    }
    [field removeFromSuperview];
  }
  [_fields removeAllObjects];
  _rows = prefs::DisplayRows(_editor);
  _surface.rowCount = _rows.size();
  _surface.needsDisplay = YES;
  _heading.stringValue = @(Tr(prefs::kPages.at(_editor.page)));
  constexpr std::array intros{Id::kPrefAccount, Id::kPrefNext,
                              Id::kPrefPrivacyNote};
  const bool live = _editor.page == prefs::kLivePage;
  _intro.stringValue =
      live ? @(_editor.Hint().c_str()) : @(Tr(intros.at(_editor.page)));
  NSInteger i = 0;
  for (const auto& row : _rows) {
    CGFloat y = 132 + i * kRowHeight;
    bool toggle = prefs::IsToggle(row);
    bool readOnly =
        row.field == prefs::kCount && !row.enabled && !row.choices.empty();
    CGFloat width = toggle ? 44 : (readOnly || live ? 194 : 170);
    CGFloat labelWidth = kBodyWidth - width - 14;
    Id detail = prefs::Detail(row);
    auto* name = Label(
        _surface, @(Tr(prefs::DisplayTitle(row))),
        NSMakeRect(178, y + (detail == Id::kEmpty ? 27 : 11), labelWidth, 21),
        14);
    [_fields addObject:name];
    if (detail != Id::kEmpty) {
      auto* note = Label(_surface, @(Tr(detail)),
                         NSMakeRect(178, y + 35, labelWidth, 35), 12, true);
      note.tag = kNote + i;
      [_fields addObject:note];
    }
    NSControl* control;
    if (toggle) {
      auto* sw = [[NSSwitch alloc] initWithFrame:NSMakeRect(0, 0, 38, 22)];
      sw.state = row.selected ? NSControlStateValueOn : NSControlStateValueOff;
      control = sw;
    } else if (row.choices.empty()) {
      control = [NSButton
          buttonWithTitle:@(Tr(row.selected ? Id::kPrefGoOn : Id::kPrefGoOff))
                   target:self
                   action:@selector(selectItem:)];
    } else if (readOnly) {
      auto* value =
          [NSTextField labelWithString:@(row.choices.at(row.selected).c_str())];
      value.alignment = NSTextAlignmentRight;
      value.textColor = Muted();
      control = value;
    } else {
      auto* picker = [[NSPopUpButton alloc] initWithFrame:NSZeroRect
                                                pullsDown:NO];
      for (const auto& option : row.choices) {
        [picker addItemWithTitle:@(option.c_str())];
      }
      [picker selectItemAtIndex:row.selected];
      control = picker;
    }
    if (!readOnly) {
      control.target = self;
      control.action = @selector(selectItem:);
      control.enabled = row.enabled;
      if (!toggle) {
        control.controlSize = NSControlSizeLarge;
      }
    }
    [control sizeToFit];
    CGFloat h = NSHeight(control.frame);
    if (toggle) {
      NSSize size = control.intrinsicContentSize;
      width = size.width > 0 ? size.width : 38;
      h = size.height > 0 ? size.height : 22;
    }
    control.frame =
        NSMakeRect(688 - width, y + std::floor((kRowHeight - h) / 2), width, h);
    control.tag = kField + i;
    control.accessibilityLabel = name.stringValue;
    control.accessibilityHelp = @(Tr(detail));
    [_surface addSubview:control];
    [_fields addObject:control];
    ++i;
  }
  [self.window recalculateKeyViewLoop];
  [self updateHint];
  if (focus >= kField && focus < kNote) {
    [self.window makeFirstResponder:[_surface viewWithTag:focus]];
  }
}
- (void)page:(NSButton*)sender {
  _editor.page = static_cast<int>(sender.tag - kPage);
  for (size_t i = 0; i < prefs::kPages.size(); ++i) {
    auto* page = (NSButton*)[_surface viewWithTag:kPage + i];
    page.state =
        page == sender ? NSControlStateValueOn : NSControlStateValueOff;
  }
  [self fill];
}
- (void)selectItem:(NSControl*)sender {
  if (!sender.enabled || sender.superview != _surface) {
    return;
  }
  const auto row = _rows.at(sender.tag - kField);
  if (row.choices.empty()) {
    if (![self windowShouldClose:self.window]) {
      return;
    }
    _editor.Choose(row, 0);
    [self close];
    return;
  }
  int index =
      prefs::IsToggle(row)
          ? ([(NSSwitch*)sender state] == NSControlStateValueOn)
          : static_cast<int>([(NSPopUpButton*)sender indexOfSelectedItem]);
  if (index < 0 || static_cast<size_t>(index) >= row.choices.size()) {
    return;
  }
  _editor.Choose(row, index);
  if (_editor.page == prefs::kLivePage) {
    // Re-read the actual state even when the live selection was rejected.
    [self fill];
    return;
  }
  auto& changed = _rows.at(sender.tag - kField);
  changed.selected = index;
  auto* note = (NSTextField*)[_surface viewWithTag:kNote + sender.tag - kField];
  note.stringValue = @(Tr(prefs::Detail(changed)));
  sender.accessibilityHelp = note.stringValue;
  [self updateHint];
}
- (void)apply:(id)sender {
  if (!_editor.SaveDraft()) {
    _saveFailed = YES;
    [self updateHint];
    return;
  }
  [NSNotificationCenter.defaultCenter
      postNotificationName:@"wRD.LanguageChanged"
                    object:nil];
  [self close];
}
- (void)cancel:(id)sender {
  [self close];
}
- (BOOL)windowShouldClose:(NSWindow*)window {
  if (!_editor.dirty()) {
    return YES;
  }
  auto* confirm = [[NSAlert alloc] init];
  confirm.messageText = @(Tr(Id::kPrefDiscard));
  [confirm addButtonWithTitle:@(Tr(Id::kCancel))];
  [confirm addButtonWithTitle:@(Tr(Id::kCloseWindow))];
  return [confirm runModal] == NSAlertSecondButtonReturn;
}
- (void)windowWillClose:(NSNotification*)notification {
  [_timer invalidate];
  active = nil;
}
@end

void remote_desktop::support::ShowMacSettings() {
  if (!active) {
    active = [[WRDPreferencesController alloc] init];
  }
  [active showWindow:nil];
  [active.window makeKeyAndOrderFront:nil];
}
