#import <AppKit/AppKit.h>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/compiler_specific.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/l10n/mac_language.h"
#include "remote_desktop/app/settings/editor.h"
#include "remote_desktop/app/support/notices.h"
#include "remote_desktop/app/support/ui.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace sp = remote_desktop::support;
namespace ds = remote_desktop::diagnostics;
namespace loc = remote_desktop::l10n;
namespace prefs = remote_desktop::prefs;
namespace {
NSView* Find(NSView* parent, Class type) {
  if ([parent isKindOfClass:type] &&
      !(type == NSTextView.class && [(NSTextView*)parent isFieldEditor])) {
    return parent;
  }
  for (NSView* child in parent.subviews) {
    if (NSView* found = Find(child, type)) {
      return found;
    }
  }
  return nil;
}
NSButton* FindButton(NSView* root, loc::Id id) {
  if ([root isKindOfClass:NSButton.class] &&
      ((NSButton*)root).tag == static_cast<NSInteger>(id)) {
    return (NSButton*)root;
  }
  for (NSView* child in root.subviews) {
    if (auto* found = FindButton(child, id)) {
      return found;
    }
  }
  return nil;
}
void Pump(double seconds) {
  [NSRunLoop.currentRunLoop
      runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

void Send(NSControl* control) {
  EXPECT_TRUE(control.enabled);
  EXPECT_TRUE([NSApp sendAction:control.action to:control.target from:control]);
}

void CheckMenuTitles(NSMenu* menu) {
  auto check = [menu](NSInteger tag, loc::Id label) {
    NSMenuItem* item = [menu itemWithTag:tag];
    NSString* title = @(loc::Tr(label));
    EXPECT_TRUE(title.length);
    EXPECT_TRUE([item.title isEqual:title]);
    EXPECT_TRUE([item.submenu.title isEqual:title]);
  };
  check(2400, loc::Id::kSessionMenu);
  check(2401, loc::Id::kHelpMenu);
}

void OpenFromMenu(NSMenu* menu, loc::Id group, loc::Id command) {
  NSMenu* submenu = [menu itemWithTitle:@(loc::Tr(group))].submenu;
  EXPECT_TRUE(submenu);
  NSInteger index = [submenu indexOfItemWithTitle:@(loc::Tr(command))];
  EXPECT_GE(index, 0);
  [submenu performActionForItemAtIndex:index];
}

void CheckSettings(loc::Language language, NSString* output) {
  EXPECT_TRUE(loc::SetLanguage(language));
  auto before = prefs::Read().values;
  sp::ShowMacSettings();
  Pump(.1);
  NSWindow* window = nil;
  for (NSWindow* candidate in NSApp.windows) {
    if (candidate.visible &&
        [candidate.title isEqual:@(loc::Tr(loc::Id::kSettings))]) {
      window = candidate;
      break;
    }
  }
  EXPECT_TRUE(window);
  auto* root = window.contentView;
  auto field = [root](NSInteger number) {
    return (NSControl*)[root viewWithTag:3050 + number];
  };
  auto* apply = (NSButton*)[root viewWithTag:1];
  auto* cancel = (NSButton*)[root viewWithTag:2];
  EXPECT_TRUE([apply.keyEquivalent isEqual:@"\r"]);
  EXPECT_TRUE([cancel.keyEquivalent isEqual:@"\e"]);
  EXPECT_TRUE(!apply.enabled);
  for (int page = 0; page < 4; ++page) {
    auto* nav = (NSButton*)[root viewWithTag:3010 + page];
    EXPECT_TRUE([nav.title isEqual:@(loc::Tr(prefs::kPages.at(page)))]);
    Send(nav);
    Pump(.06);
    [window display];
    for (int i = 0; i < 4; ++i) {
      EXPECT_EQ([(NSButton*)[root viewWithTag:3010 + i] state] ==
                    NSControlStateValueOn,
                i == page);
      NSControl* item = field(i);
      EXPECT_TRUE(item && item.accessibilityLabel.length);
      EXPECT_TRUE(NSContainsRect(root.bounds, item.frame));
      EXPECT_GT(NSHeight(item.frame), 0);
      EXPECT_GT(NSWidth(item.frame), 0);
      EXPECT_GE(NSMinX(item.frame), NSMaxX(nav.frame));
      EXPECT_LE(NSMaxY(item.frame), NSMinY(apply.frame));
      if (i) {
        EXPECT_LT(NSMaxY(field(i - 1).frame), NSMinY(item.frame));
      }
    }
    if (page == 0) {
      EXPECT_TRUE([field(3) isKindOfClass:NSSwitch.class]);
    } else if (page == 1) {
      EXPECT_TRUE([field(2) isKindOfClass:NSSwitch.class] && !field(2).enabled);
      EXPECT_EQ([(NSPopUpButton*)field(3) numberOfItems], 4);
      EXPECT_TRUE([field(3).accessibilityLabel
          isEqual:@(loc::Tr(loc::Id::kPrefScale))]);
    } else if (page == 2) {
      EXPECT_TRUE([field(1) isKindOfClass:NSSwitch.class]);
      EXPECT_TRUE([[(NSTextField*)field(2) stringValue]
          isEqual:@(loc::Tr(loc::Id::kPrefAlwaysAsk))]);
    } else {
      for (int i = 0; i < 4; ++i) {
        EXPECT_TRUE([[(NSTextField*)field(i) stringValue]
            isEqual:@(loc::Tr(loc::Id::kPrefNotConnected))]);
      }
    }
    if (output) {
      auto* bitmap = [root bitmapImageRepForCachingDisplayInRect:root.bounds];
      EXPECT_TRUE(bitmap);
      [root cacheDisplayInRect:root.bounds toBitmapImageRep:bitmap];
      NSString* name = [NSString
          stringWithFormat:@"mac-settings-%d-%@.png", page,
                           language == loc::Language::kChinese ? @"zh" : @"en"];
      EXPECT_TRUE([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                        properties:@{}]
          writeToFile:[output stringByAppendingPathComponent:name]
           atomically:YES]);
    }
  }
  Send((NSButton*)[root viewWithTag:3010]);
  auto* reminder = (NSPopUpButton*)field(1);
  [reminder selectItemAtIndex:2];
  Send(reminder);
  EXPECT_TRUE([[(NSTextField*)[root viewWithTag:3071] stringValue]
      isEqual:@(loc::Tr(loc::Id::kPrefTimeout60))]);
  auto* audio = (NSSwitch*)field(3);
  audio.state = NSControlStateValueOff;
  Send(audio);
  EXPECT_TRUE(apply.enabled);
  const bool save = language == loc::Language::kChinese;
  Send(save ? apply : cancel);
  Pump(.03);
  EXPECT_TRUE(!window.visible);
  if (save) {
    before[prefs::kReminder] = 2;
    before[prefs::kPlayback] = 0;
  }
  EXPECT_TRUE(prefs::Read().values == before);
}
}  // namespace
namespace {
const char* preview_directory = nullptr;
}  // namespace

TEST(MacSupportTest, LocalizedMenusAndDiagnostics) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  EXPECT_TRUE(profile.CreateUniqueTempDir());
  EXPECT_TRUE(
      base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
  @autoreleasepool {
    [NSApplication sharedApplication];
    if (preview_directory) {
      NSImage* icon = [[NSImage alloc]
          initWithContentsOfFile:
              [@(preview_directory)
                  stringByAppendingPathComponent:@"assist.png"]];
      if (icon) {
        NSApp.applicationIconImage = icon;
      }
    }
    EXPECT_TRUE(loc::SetLanguage(loc::Language::kEnglish));
    loc::InstallMacAppMenu(true);
    NSMenu* menu = NSApp.mainMenu;
    EXPECT_TRUE([[menu itemAtIndex:0].submenu
        itemWithTag:static_cast<NSInteger>(sp::Command::kAbout)]);
    CheckMenuTitles(menu);
    EXPECT_GT(sp::Notice(0).size(), 1000u);
    EXPECT_GT(sp::Notice(1).size(), 20000u);
    EXPECT_GT(sp::Notice(2).size(), 1000u);
    EXPECT_GT(sp::Notice(3).size(), 1000u);
    ds::Begin(false);
    ds::Observe("FIRST_FRAME 1920x1080");
    ds::ReceivedFrame(1920, 1080);
    ds::PaintedFrame("Metal", 1);
    for (auto page : {sp::Page::kAbout, sp::Page::kConnection,
                      sp::Page::kDiagnostics, sp::Page::kLicenses}) {
      fprintf(stderr, "PAGE %d\n", static_cast<int>(page));
      if (page == sp::Page::kConnection) {
        OpenFromMenu(menu, loc::Id::kSessionMenu, loc::Id::kConnectionInfo);
      } else if (page == sp::Page::kDiagnostics) {
        OpenFromMenu(menu, loc::Id::kHelpMenu, loc::Id::kExportDiagnostics);
      } else {
        sp::ShowMacWindow(page);
      }
      Pump(0.1);
      NSWindow* window = nil;
      for (NSWindow* candidate in NSApp.windows) {
        if ([candidate.title isEqual:@(sp::PageTitle(page).c_str())]) {
          window = candidate;
        }
      }
      fprintf(stderr, "WINDOW %d %p\n", static_cast<int>(page),
              (__bridge void*)window);
      EXPECT_TRUE(window);
      NSTextView* text =
          (NSTextView*)Find(window.contentView, NSTextView.class);
      fprintf(stderr, "TEXT %lu\n",
              static_cast<unsigned long>(text.string.length));
      if (page == sp::Page::kAbout) {
        EXPECT_TRUE(!text);
        EXPECT_TRUE(Find(window.contentView, NSButton.class));
        EXPECT_TRUE(Find(window.contentView, NSImageView.class));
      } else {
        EXPECT_TRUE(text.string.length);
      }
      if (page == sp::Page::kLicenses) {
        EXPECT_TRUE(!Find(window.contentView, NSPopUpButton.class));
        int index = 0;
        for (auto id : {loc::Id::kThirdPartyLicense, loc::Id::kRustNav,
                        loc::Id::kOwnLicense}) {
          auto* b = FindButton(window.contentView, id);
          EXPECT_TRUE(b);
          [NSApp sendAction:b.action to:b.target from:b];
          int notice = index == 0 ? 1 : index == 1 ? 2 : 0;
          EXPECT_TRUE([text.string isEqual:@(sp::NoticeText(notice).c_str())]);
          ++index;
        }
        auto* search =
            (NSSearchField*)Find(window.contentView, NSSearchField.class);
        EXPECT_TRUE(search);
        search.stringValue = @"Redistribution";
        [NSApp sendAction:search.action to:search.target from:search];
        EXPECT_TRUE(text.selectedRange.length);
      }
      [window display];
      if (preview_directory) {
        auto rect = window.contentView.bounds;
        NSBitmapImageRep* bitmap =
            [window.contentView bitmapImageRepForCachingDisplayInRect:rect];
        EXPECT_TRUE(bitmap);
        [window.contentView cacheDisplayInRect:rect toBitmapImageRep:bitmap];
        NSString* path = [@(preview_directory)
            stringByAppendingPathComponent:
                [NSString
                    stringWithFormat:@"mac-%d-en.png", static_cast<int>(page)]];
        EXPECT_TRUE([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                          properties:@{}] writeToFile:path
                                                           atomically:YES]);
      }
      EXPECT_TRUE(loc::SetLanguage(loc::Language::kChinese));
      loc::InstallMacAppMenu(true);
      EXPECT_TRUE(NSApp.mainMenu == menu);
      CheckMenuTitles(menu);
      Pump(0.6);
      EXPECT_TRUE([window.title isEqual:@(sp::PageTitle(page).c_str())]);
      [window.contentView layoutSubtreeIfNeeded];
      EXPECT_GE(window.contentView.bounds.size.height, 380);
      if (page == sp::Page::kAbout) {
        EXPECT_GE(window.contentView.bounds.size.width, 480);
      }
      [window display];
      if (preview_directory) {
        auto rect = window.contentView.bounds;
        NSBitmapImageRep* bitmap =
            [window.contentView bitmapImageRepForCachingDisplayInRect:rect];
        EXPECT_TRUE(bitmap);
        [window.contentView cacheDisplayInRect:rect toBitmapImageRep:bitmap];
        NSString* path = [@(preview_directory)
            stringByAppendingPathComponent:
                [NSString
                    stringWithFormat:@"mac-%d.png", static_cast<int>(page)]];
        EXPECT_TRUE([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                          properties:@{}] writeToFile:path
                                                           atomically:YES]);
      }
      if (page == sp::Page::kConnection || page == sp::Page::kDiagnostics) {
        auto* b = FindButton(window.contentView, page == sp::Page::kConnection
                                                     ? loc::Id::kMoreInformation
                                                     : loc::Id::kPreviewExport);
        EXPECT_TRUE(b);
        EXPECT_TRUE(text.enclosingScrollView.hidden);
        NSString* before = text.string;
        [NSApp sendAction:b.action to:b.target from:b];
        Pump(.1);
        EXPECT_TRUE(!text.enclosingScrollView.hidden);
        if (page == sp::Page::kDiagnostics) {
          EXPECT_TRUE([text.string isEqual:before]);
        }
        if (preview_directory) {
          auto rect = window.contentView.bounds;
          auto* bitmap =
              [window.contentView bitmapImageRepForCachingDisplayInRect:rect];
          EXPECT_TRUE(bitmap);
          [window.contentView cacheDisplayInRect:rect toBitmapImageRep:bitmap];
          NSString* path = [@(preview_directory)
              stringByAppendingPathComponent:
                  [NSString stringWithFormat:@"mac-%d-expanded.png",
                                             static_cast<int>(page)]];
          EXPECT_TRUE([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                            properties:@{}] writeToFile:path
                                                             atomically:YES]);
        }
        [NSApp sendAction:b.action to:b.target from:b];
        Pump(.05);
        EXPECT_TRUE(text.enclosingScrollView.hidden);
      }
      [window close];
      Pump(0.01);
      EXPECT_TRUE(loc::SetLanguage(loc::Language::kEnglish));
      loc::InstallMacAppMenu(true);
      CheckMenuTitles(menu);
    }
    NSString* output = preview_directory ? @(preview_directory) : nil;
    CheckSettings(loc::Language::kEnglish, output);
    CheckSettings(loc::Language::kChinese, output);
    puts("PASS AppKit settings pages, reminder, playback, cancel and save");
    puts("PASS AppKit support menus, offline notices, language changes and "
         "native windows");
  }
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  if (argc > 1) {
    preview_directory = UNSAFE_BUFFERS(argv[1]);
  }
  return RUN_ALL_TESTS();
}
