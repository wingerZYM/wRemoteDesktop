#import <AppKit/AppKit.h>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/check.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#import "remote_desktop/app/l10n/mac_language.h"
#import "remote_desktop/host/mac/sharing_ui.h"

int main() {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  CHECK(profile.CreateUniqueTempDir());
  CHECK(base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
  using namespace remote_desktop::l10n;
  @autoreleasepool {
    [NSApplication sharedApplication];
    CHECK(SetLanguage(Language::kEnglish));
    for (bool viewer : {false, true}) {
      InstallMacAppMenu(viewer);
      NSMenu* main = NSApp.mainMenu;
      CHECK_EQ(main.numberOfItems, viewer ? 4 : 3);
      NSMenu* application = [main itemAtIndex:0].submenu;
      NSMenu* languages = [application itemAtIndex:1].submenu;
      CHECK([languages.title containsString:@"Language"]);
      CHECK_EQ(languages.numberOfItems, 3);
      NSMenuItem* extra = [main addItemWithTitle:@"System" action:nullptr keyEquivalent:@""];
      for (NSInteger index : {1, 0, 2}) {
        [languages performActionForItemAtIndex:index];
        InstallMacAppMenu(viewer);
        CHECK(NSApp.mainMenu == main && [application itemAtIndex:1].submenu == languages);
        CHECK_EQ(static_cast<NSInteger>(Preference()), index);
        for (NSMenuItem* item in languages.itemArray) {
          CHECK_EQ(item.state, item.tag == index ? NSControlStateValueOn
                                                 : NSControlStateValueOff);
        }
      }
      CHECK([main indexOfItem:extra] >= 0);
      [main removeItem:extra];
    }
    NSAlert* prompt = WRDSharingPrompt(nil, nullptr, nullptr);
    CHECK([prompt.buttons.firstObject.title isEqual:@"Cancel"]);
    CHECK(prompt.window.defaultButtonCell == prompt.buttons.firstObject.cell);
    NSWindow* bar =
        [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 320, 70)
                                    styleMask:NSWindowStyleMaskBorderless
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    NSButton* stop = [NSButton buttonWithTitle:@"" target:nil action:nullptr];
    WRDLayoutSharingBar(bar, stop, nil);
    CHECK([stop.title isEqual:@"Stop sharing"]);
    NSMenu* main = NSApp.mainMenu;
    NSMenu* languages = [[main itemAtIndex:0].submenu itemAtIndex:1].submenu;
    [languages performActionForItemAtIndex:1];
    CHECK(NSApp.mainMenu == main);
    CHECK([stop.title isEqual:@"停止共享"]);
    CHECK([bar.title isEqual:@"远程协助 · 正在共享"]);
    // A decision already on screen retains its original language and default.
    CHECK([prompt.buttons.firstObject.title isEqual:@"Cancel"]);
    CHECK(prompt.window.defaultButtonCell == prompt.buttons.firstObject.cell);
    NSAlert* next = WRDSharingPrompt(nil, nullptr, nullptr);
    CHECK([next.buttons.firstObject.title isEqual:@"取消"]);
    CHECK(next.window.defaultButtonCell == next.buttons.firstObject.cell);
    puts("PASS AppKit consent default, pending prompt and live sharing bar");
  }
}
