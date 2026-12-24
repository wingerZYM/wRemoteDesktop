#include "remote_desktop/app/support/ui.h"
#import "remote_desktop/app/l10n/mac_language.h"

#include "remote_desktop/app/l10n/language.h"

static NSNotificationName const WRDLanguageChanged = @"wRD.LanguageChanged";

namespace loc = remote_desktop::l10n;
@interface WRDLanguageWatcher : NSView
@property(nonatomic, copy) void (^update)();
@end

@implementation WRDLanguageWatcher {
  NSTimer* _timer;
  loc::Language _effective;
  loc::Language _preference;
}
@synthesize update = _update;

- (void)refresh {
  _effective = loc::EffectiveLanguage();
  _preference = loc::Preference();
  if (self.update) {
    self.update();
  }
}
- (void)languageChanged:(NSNotification*)notification {
  [self refresh];
}
- (void)viewDidMoveToWindow {
  [super viewDidMoveToWindow];
  [NSNotificationCenter.defaultCenter removeObserver:self
                                                name:WRDLanguageChanged
                                              object:nil];
  [_timer invalidate];
  _timer = nil;
  if (!self.window) {
    return;
  }
  [NSNotificationCenter.defaultCenter addObserver:self
                                         selector:@selector(languageChanged:)
                                             name:WRDLanguageChanged
                                           object:nil];
  [self refresh];
  __weak WRDLanguageWatcher* weakSelf = self;
  _timer = [NSTimer
      scheduledTimerWithTimeInterval:0.5
                             repeats:YES
                               block:^(NSTimer* timer) {
                                 WRDLanguageWatcher* control = weakSelf;
                                 if (!control) {
                                   [timer invalidate];
                                   return;
                                 }
                                 loc::RefreshLanguage();
                                 if (control->_effective !=
                                         loc::EffectiveLanguage() ||
                                     control->_preference !=
                                         loc::Preference()) {
                                   [control refresh];
                                 }
                               }];
}
@end

// AppKit can insert system items and move commands while a menu is open.
// Keep references to the commands we own so a language change only edits
// titles.
@interface WRDMainMenu : NSMenu
@property(nonatomic) BOOL includesEditMenu;
- (NSMenuItem*)addCommand:(loc::Id)message
                   toMenu:(NSMenu*)menu
                   action:(SEL)action
                      key:(NSString*)key;
- (void)refreshTitles;
@end

@implementation WRDMainMenu {
  NSMutableArray<NSMenuItem*>* _commands;
}
@synthesize includesEditMenu = _includesEditMenu;
- (NSMenuItem*)addCommand:(loc::Id)message
                   toMenu:(NSMenu*)menu
                   action:(SEL)action
                      key:(NSString*)key {
  if (!_commands) {
    _commands = [[NSMutableArray alloc] init];
  }
  NSMenuItem* item = [menu addItemWithTitle:@(loc::Tr(message))
                                     action:action
                              keyEquivalent:key];
  item.tag = static_cast<NSInteger>(message);
  [_commands addObject:item];
  return item;
}
- (void)showSettings:(id)sender { remote_desktop::support::ShowMacSettings(); }
- (void)refreshTitles {
  for (NSMenuItem* item in _commands) {
    item.title = @(loc::Tr(static_cast<loc::Id>(item.tag)));
    item.submenu.title = item.title;
  }
}
@end

namespace remote_desktop::l10n {
void InstallMacAppMenu(bool include_edit_menu) {
  if ([NSApp.mainMenu isKindOfClass:WRDMainMenu.class]) {
    auto* menu = (WRDMainMenu*)NSApp.mainMenu;
    if (menu.includesEditMenu == include_edit_menu) {
      [menu refreshTitles];
      support::InstallMacMenus(menu);
      return;
    }
  }
  WRDMainMenu* menu = [[WRDMainMenu alloc] init];
  menu.includesEditMenu = include_edit_menu;
  NSMenuItem* app = [menu addItemWithTitle:@""
                                    action:nullptr
                             keyEquivalent:@""];
  app.submenu = [[NSMenu alloc] init];
  NSMenuItem* setting = [menu addCommand:Id::kPreferences toMenu:app.submenu
                                    action:@selector(showSettings:) key:@","];
  setting.target = menu;
  [app.submenu addItem:NSMenuItem.separatorItem];
  [menu addCommand:Id::kQuit
            toMenu:app.submenu
            action:@selector(terminate:)
               key:@"q"];
  if (include_edit_menu) {
    NSMenuItem* edit = [menu addCommand:Id::kEdit
                                 toMenu:menu
                                 action:nullptr
                                    key:@""];
    edit.submenu = [[NSMenu alloc] initWithTitle:edit.title];
    [menu addCommand:Id::kCopy
              toMenu:edit.submenu
              action:@selector(copy:)
                 key:@"c"];
    [menu addCommand:Id::kPaste
              toMenu:edit.submenu
              action:@selector(paste:)
                 key:@"v"];
    [menu addCommand:Id::kSelectAll
              toMenu:edit.submenu
              action:@selector(selectAll:)
                 key:@"a"];
  }
  support::InstallMacMenus(menu);
  NSApp.mainMenu = menu;
}

void WatchMacLanguage(NSView* parent, void (^update)()) {
  auto* watch = [[WRDLanguageWatcher alloc] initWithFrame:NSZeroRect];
  watch.update = update;
  [parent addSubview:watch];
}
}  // namespace remote_desktop::l10n
