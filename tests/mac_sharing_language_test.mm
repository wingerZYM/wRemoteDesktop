#import <AppKit/AppKit.h>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#import "remote_desktop/app/l10n/mac_language.h"
#include "remote_desktop/app/settings/editor.h"
#include "base/functional/bind.h"
#include "remote_desktop/host/manual_control.h"
#import "remote_desktop/host/mac/sharing_ui.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
namespace prefs = remote_desktop::prefs;

NSEvent* Key(NSString* text, unsigned short code, NSWindow* window) {
  return [NSEvent keyEventWithType:NSEventTypeKeyDown
                          location:NSZeroPoint
                     modifierFlags:window ? 0 : NSEventModifierFlagCommand
                         timestamp:0
                      windowNumber:window.windowNumber
                           context:nil
                        characters:text
       charactersIgnoringModifiers:text
                         isARepeat:NO
                           keyCode:code];
}

NSWindow* SettingsWindow() {
  using namespace remote_desktop::l10n;
  for (NSWindow* window in NSApp.windows) {
    if (window.isVisible && [window.title isEqual:@(Tr(Id::kSettings))]) {
      return window;
    }
  }
  return nil;
}

void CheckBar(NSButton* stop, CGFloat limit) {
  using namespace remote_desktop::l10n;
  NSView* bar = stop.superview;
  auto& manual = remote_desktop::ManualControl::Get();
  manual.Bind(base::BindRepeating([](bool) {}));
  NSButton* pause = nil;
  NSButton* more = nil;
  for (NSView* view in bar.subviews) {
    if ([view isKindOfClass:NSButton.class] &&
        [[(NSButton*)view title] isEqual:@(Tr(Id::kSharingMore))]) {
      more = (NSButton*)view;
    }
    if ([view isKindOfClass:NSButton.class] &&
        [[(NSButton*)view title] isEqual:@(Tr(Id::kPauseRemote))]) {
      pause = (NSButton*)view;
    }
  }
  EXPECT_TRUE(more && stop.enabled && !stop.hidden);
  NSSize size = bar.bounds.size;
  NSRect stopFrame = stop.frame;
  fprintf(stderr, "AppKit bar language %d limit %.0f size %.0f x %.0f\n",
          static_cast<int>(EffectiveLanguage()), limit, size.width,
          size.height);
  if (limit) {
    EXPECT_LE(size.width, limit);
  } else {
    EXPECT_LE(size.height, 44);
  }
  for (int step : {0, 1, 2}) {
    const bool expanded = step == 1;
    EXPECT_TRUE(NSEqualRects(bar.frame, bar.window.contentView.bounds));
    EXPECT_TRUE(NSEqualRects(stop.frame, stopFrame));
    EXPECT_TRUE(expanded ? NSHeight(bar.bounds) > size.height
                         : NSEqualSizes(bar.bounds.size, size));
    EXPECT_TRUE([more.title
        isEqual:@(Tr(expanded ? Id::kSharingLess : Id::kSharingMore))]);
    int labels = 0;
    for (NSView* child in bar.subviews) {
      if (child.hidden) {
        continue;
      }
      EXPECT_TRUE(NSContainsRect(bar.bounds, child.frame));
      for (NSView* other in bar.subviews) {
        EXPECT_TRUE(child == other || other.hidden ||
                    !NSIntersectsRect(child.frame, other.frame));
      }
      if ([child isKindOfClass:NSTextField.class]) {
        auto* label = (NSTextField*)child;
        EXPECT_TRUE([label.stringValue
            isEqual:@(Tr(labels ? Id::kSharingDetail : Id::kSharingHeading))]);
        NSRect space = NSMakeRect(0, 0, NSWidth(child.bounds), CGFLOAT_MAX);
        NSSize needed = [label.cell cellSizeForBounds:space];
        EXPECT_LE(needed.height, NSHeight(child.bounds));
        EXPECT_LE(needed.width, NSWidth(child.bounds));
        ++labels;
      }
    }
    EXPECT_EQ(labels, expanded ? 2 : 1);
    EXPECT_TRUE(pause && pause.hidden != expanded);
    if (expanded) {
      EXPECT_TRUE([pause sendAction:pause.action to:pause.target]);
      EXPECT_FALSE(manual.paused());
    }
    if (step != 2) {
      EXPECT_TRUE([more sendAction:more.action to:more.target]);
    }
  }
  manual.Toggle();
  EXPECT_TRUE([more sendAction:more.action to:more.target]);
  EXPECT_TRUE([pause.title isEqual:@(Tr(Id::kResumeRemote))]);
  EXPECT_TRUE([more sendAction:more.action to:more.target]);
  bool pausedHeading = false;
  for (NSView* child in bar.subviews) {
    if ([child isKindOfClass:NSTextField.class] && !child.hidden &&
        [[(NSTextField*)child stringValue] isEqual:@(Tr(Id::kSharingPaused))]) {
      pausedHeading = true;
    }
  }
  EXPECT_TRUE(pausedHeading && stop.enabled && !stop.hidden);
  manual.Bind({});
  [more sendAction:more.action to:more.target];
  [more sendAction:more.action to:more.target];
}

void CheckSettings(NSMenu* main, bool save) {
  auto before = prefs::Read().values;
  EXPECT_TRUE([main performKeyEquivalent:Key(@",", 43, nil)]);
  NSWindow* dialog = SettingsWindow();
  EXPECT_TRUE(dialog);
  using namespace remote_desktop::l10n;
  NSView* root = dialog.contentView;
  auto tab = [root](NSInteger page) {
    return (NSButton*)[root viewWithTag:3010 + page];
  };
  auto field = [root](NSInteger index) {
    return (NSControl*)[root viewWithTag:3050 + index];
  };
  auto* apply = (NSButton*)[root viewWithTag:1];
  auto* cancel = (NSButton*)[root viewWithTag:2];
  EXPECT_TRUE([apply.keyEquivalent isEqual:@"\r"] && !apply.enabled);
  EXPECT_TRUE([cancel.keyEquivalent isEqual:@"\e"] && cancel.enabled);
  EXPECT_TRUE(dialog.initialFirstResponder == tab(0));
  const NSInteger choice = before[prefs::kReminder] == prefs::kUnlimitedReminder
                               ? 2 : prefs::kUnlimitedReminder;
  const bool playback = !before[prefs::kPlayback];
  bool edited = false;
  for (NSInteger page : {0, 1, 2, 3, 0}) {
    NSButton* nav = tab(page);
    EXPECT_TRUE([nav isKindOfClass:NSButton.class] && nav.enabled);
    EXPECT_TRUE([nav sendAction:nav.action to:nav.target]);
    for (NSView* view in root.subviews) {
      EXPECT_TRUE(NSContainsRect(root.bounds, view.frame));
    }
    NSMutableArray<NSControl*>* fields = [NSMutableArray array];
    for (NSInteger i = 0; i < 4; ++i) {
      EXPECT_TRUE([tab(i).title isEqual:@(Tr(prefs::kPages.at(i)))]);
      EXPECT_EQ(tab(i).state == NSControlStateValueOn, i == page);
      NSControl* item = field(i);
      EXPECT_TRUE(item && item.accessibilityLabel.length);
      EXPECT_TRUE(!NSIsEmptyRect(item.frame));
      EXPECT_GE(NSMinX(item.frame), NSMaxX(nav.frame));
      EXPECT_LE(NSMaxY(item.frame), NSMinY(apply.frame));
      if (i) {
        EXPECT_LT(NSMaxY(field(i - 1).frame), NSMinY(item.frame));
      }
      if (page == 3 || (page == 2 && i >= 2)) {
        EXPECT_TRUE([item isKindOfClass:NSTextField.class]);
        auto* label = (NSTextField*)item;
        EXPECT_TRUE(!label.editable && label.stringValue.length);
        if (page == 3) {
          EXPECT_TRUE([label.stringValue isEqual:@(Tr(Id::kPrefNotConnected))]);
        } else if (i == 2) {
          EXPECT_TRUE([label.stringValue isEqual:@(Tr(Id::kPrefAlwaysAsk))]);
        }
        continue;
      }
      if ((page == 0 && i == 3) || (page == 1 && i == 2) ||
          (page == 2 && i == 1)) {
        EXPECT_TRUE([item isKindOfClass:NSSwitch.class]);
      } else {
        EXPECT_TRUE([item isKindOfClass:NSPopUpButton.class]);
        EXPECT_GT([(NSPopUpButton*)item numberOfItems], 1);
      }
      EXPECT_EQ(!!item.enabled, !(page == 1 && i == 2));
      if (item.enabled) {
        [fields addObject:item];
      }
    }
    EXPECT_TRUE(!field(4));
    if (page == 0) {
      auto* reminder = (NSPopUpButton*)field(1);
      auto* audio = (NSSwitch*)field(3);
      if (!edited) {
        edited = true;
        EXPECT_EQ(reminder.numberOfItems, 4);
        EXPECT_EQ(reminder.indexOfSelectedItem, before[prefs::kReminder]);
        EXPECT_EQ(audio.state == NSControlStateValueOn, !playback);
        [reminder selectItemAtIndex:choice];
        EXPECT_TRUE([reminder sendAction:reminder.action to:reminder.target]);
        audio.state = playback ? NSControlStateValueOn : NSControlStateValueOff;
        EXPECT_TRUE([audio sendAction:audio.action to:audio.target]);
      }
      EXPECT_EQ(reminder.indexOfSelectedItem, choice);
      EXPECT_EQ(audio.state == NSControlStateValueOn, playback);
      EXPECT_TRUE([reminder.accessibilityHelp
          isEqual:@(Tr(choice == 2 ? Id::kPrefTimeout60
                                   : Id::kPrefUnlimitedNote))]);
    }
    if (page == 1) {
      auto* codec = (NSPopUpButton*)field(0);
      EXPECT_EQ(codec.numberOfItems, 4);
      EXPECT_EQ(codec.indexOfSelectedItem, before[prefs::kCodec]);
      [codec selectItemAtIndex:prefs::kPreferVP9];
      EXPECT_TRUE([codec sendAction:codec.action to:codec.target]);
      EXPECT_TRUE([codec.title isEqual:@(Tr(Id::kPrefVP9))]);
      EXPECT_TRUE([codec.accessibilityHelp isEqual:@(Tr(Id::kPrefVP9Note))]);
    }
    EXPECT_EQ(!!apply.enabled, page != 3);
    EXPECT_TRUE(prefs::Read().values == before);
    // Start at the first sidebar item, above every row. AppKit can interleave
    // the other radio buttons with the rows in its spatial key-view order.
    // Traverse the native loop without changing system keyboard access.
    NSMutableSet<NSView*>* visited = [NSMutableSet setWithObject:tab(0)];
    NSView* current = tab(0);
    [fields addObject:cancel];
    if (apply.enabled) {
      [fields addObject:apply];
    }
    for (NSControl* item in fields) {
      do {
        NSView* next = current.nextKeyView;
        EXPECT_TRUE(next && ![visited containsObject:next]);
        EXPECT_TRUE(next.previousKeyView == current);
        [visited addObject:next];
        current = next;
      } while (current != item);
    }
  }
  EXPECT_TRUE([dialog performKeyEquivalent:save ? Key(@"\r", 36, dialog)
                                                : Key(@"\e", 53, dialog)]);
  EXPECT_TRUE(!dialog.isVisible);
  if (save) {
    before[prefs::kReminder] = choice;
    before[prefs::kCodec] = prefs::kPreferVP9;
    before[prefs::kPlayback] = playback;
  }
  EXPECT_TRUE(prefs::Read().values == before);
}
}  // namespace

TEST(MacSharingTest, PromptAndLiveBar) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  EXPECT_TRUE(profile.CreateUniqueTempDir());
  EXPECT_TRUE(
      base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
  using namespace remote_desktop::l10n;
  @autoreleasepool {
    [NSApplication sharedApplication];
    EXPECT_TRUE(SetLanguage(Language::kEnglish));
    for (bool viewer : {false, true}) {
      InstallMacAppMenu(viewer);
      NSMenu* main = NSApp.mainMenu;
      EXPECT_EQ(main.numberOfItems, viewer ? 4 : 3);
      NSMenu* application = [main itemAtIndex:0].submenu;
      NSMenuItem* setting = [application itemAtIndex:1];
      EXPECT_TRUE([setting.title containsString:@"Settings"]);
      EXPECT_TRUE([setting.keyEquivalent isEqual:@","]);
      EXPECT_TRUE(setting.target && setting.action);
      [application performActionForItemAtIndex:1];
      NSWindow* dialog = SettingsWindow();
      EXPECT_TRUE(dialog);
      [dialog performClose:nil];
      EXPECT_TRUE(!dialog.isVisible);
      for (auto language : {Language::kChinese, Language::kEnglish}) {
        EXPECT_TRUE(SetLanguage(language));
        for (bool save : {false, true}) {
          @autoreleasepool {
            fprintf(stderr, "AppKit viewer=%d language=%d save=%d\n", viewer,
                    static_cast<int>(language), save);
            CheckSettings(main, save);
          }
        }
      }
      puts("PASS AppKit settings shortcuts, key views, discard and save");
      NSMenuItem* extra = [main addItemWithTitle:@"System"
                                          action:nullptr
                                   keyEquivalent:@""];
      for (NSInteger index : {1, 0, 2}) {
        EXPECT_TRUE(SetLanguage(static_cast<Language>(index)));
        InstallMacAppMenu(viewer);
        EXPECT_TRUE(NSApp.mainMenu == main &&
                    [application itemAtIndex:1] == setting);
        EXPECT_TRUE([setting.title isEqual:@(Tr(Id::kPreferences))]);
        EXPECT_EQ(static_cast<NSInteger>(Preference()), index);
      }
      EXPECT_TRUE([main indexOfItem:extra] >= 0);
      [main removeItem:extra];
    }
    NSAlert* prompt = WRDSharingPrompt(nil, nullptr, nullptr);
    auto* interval = (NSPopUpButton*)prompt.accessoryView;
    ASSERT_EQ(interval.numberOfItems, 4);
    EXPECT_EQ(interval.indexOfSelectedItem, prefs::Session()[prefs::kReminder]);
    [interval selectItemAtIndex:prefs::kUnlimitedReminder];
    EXPECT_TRUE([interval.title containsString:@(Tr(Id::kPrefUnlimited))]);
    EXPECT_GE(NSWidth(interval.frame), ceil(interval.fittingSize.width));
    EXPECT_TRUE([prompt.buttons.firstObject.title isEqual:@"Cancel"]);
    EXPECT_TRUE(prompt.window.defaultButtonCell ==
                prompt.buttons.firstObject.cell);
    NSWindow* bar =
        [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 320, 70)
                                    styleMask:NSWindowStyleMaskBorderless
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    NSButton* stop = [NSButton buttonWithTitle:@"" target:nil action:nullptr];
    NSButton* alignment = [NSButton buttonWithTitle:@"▲"
                                             target:nil
                                             action:nullptr];
    WRDLayoutSharingBar(bar, stop, alignment);
    EXPECT_TRUE([stop.title isEqual:@"Stop sharing"]);
    CheckBar(stop, 0);
    NSWindow* narrow =
        [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 280, 70)
                                    styleMask:NSWindowStyleMaskBorderless
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    NSButton* stop2 = [NSButton buttonWithTitle:@"" target:nil action:nullptr];
    NSButton* move = [NSButton buttonWithTitle:@"▲" target:nil action:nullptr];
    WRDLayoutSharingBar(narrow, stop2, move, nil, 280);
    CheckBar(stop2, 280);
    NSMenu* main = NSApp.mainMenu;
    EXPECT_TRUE(SetLanguage(Language::kChinese));
    [NSNotificationCenter.defaultCenter
        postNotificationName:@"wRD.LanguageChanged"
                      object:nil];
    EXPECT_TRUE(NSApp.mainMenu == main);
    EXPECT_TRUE([stop.title isEqual:@"停止共享"]);
    CheckBar(stop, 0);
    CheckBar(stop2, 280);
    EXPECT_TRUE([bar.title isEqual:@"远程协助 · 正在共享"]);
    // A decision already on screen retains its original language and default.
    EXPECT_TRUE([prompt.buttons.firstObject.title isEqual:@"Cancel"]);
    EXPECT_TRUE(prompt.window.defaultButtonCell ==
                prompt.buttons.firstObject.cell);
    NSAlert* next = WRDSharingPrompt(nil, nullptr, nullptr);
    EXPECT_TRUE([next.buttons.firstObject.title isEqual:@"取消"]);
    EXPECT_TRUE(next.window.defaultButtonCell == next.buttons.firstObject.cell);
    puts("PASS AppKit consent default, pending prompt and live sharing bar");
  }
}
