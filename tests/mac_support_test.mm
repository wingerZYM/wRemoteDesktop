#import <AppKit/AppKit.h>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/check.h"
#include "base/compiler_specific.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/l10n/mac_language.h"
#include "remote_desktop/app/support/notices.h"
#include "remote_desktop/app/support/ui.h"

namespace sp = remote_desktop::support;
namespace ds = remote_desktop::diagnostics;
namespace loc = remote_desktop::l10n;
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
}  // namespace
int main(int argc, char** argv) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  CHECK(profile.CreateUniqueTempDir());
  CHECK(base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
  @autoreleasepool {
    [NSApplication sharedApplication];
    if (argc > 1) {
      NSImage* icon = [[NSImage alloc]
          initWithContentsOfFile:
              [@(UNSAFE_BUFFERS(argv[1]))
                  stringByAppendingPathComponent:@"assist.png"]];
      if (icon) {
        NSApp.applicationIconImage = icon;
      }
    }
    CHECK(loc::SetLanguage(loc::Language::kEnglish));
    loc::InstallMacAppMenu(true);
    NSMenu* menu = NSApp.mainMenu;
    CHECK([[menu itemAtIndex:0].submenu
        itemWithTag:static_cast<NSInteger>(sp::Command::kAbout)]);
    CHECK([menu itemWithTag:2400]);
    CHECK([menu itemWithTag:2401]);
    CHECK_GT(sp::Notice(0).size(), 1000u);
    CHECK_GT(sp::Notice(1).size(), 20000u);
    CHECK_GT(sp::Notice(2).size(), 1000u);
    CHECK_GT(sp::Notice(3).size(), 1000u);
    ds::Begin(false);
    ds::Observe("FIRST_FRAME 1920x1080");
    ds::ReceivedFrame(1920, 1080);
    ds::PaintedFrame("Metal", 1);
    for (auto page : {sp::Page::kAbout, sp::Page::kConnection,
                      sp::Page::kDiagnostics, sp::Page::kLicenses}) {
      fprintf(stderr, "PAGE %d\n", static_cast<int>(page));
      sp::ShowMacWindow(page);
      Pump(0.1);
      NSWindow* window = nil;
      for (NSWindow* candidate in NSApp.windows) {
        if ([candidate.title isEqual:@(sp::PageTitle(page).c_str())]) {
          window = candidate;
        }
      }
      fprintf(stderr, "WINDOW %d %p\n", static_cast<int>(page),
              (__bridge void*)window);
      CHECK(window);
      NSTextView* text =
          (NSTextView*)Find(window.contentView, NSTextView.class);
      fprintf(stderr, "TEXT %lu\n",
              static_cast<unsigned long>(text.string.length));
      if (page == sp::Page::kAbout) {
        CHECK(!text);
        CHECK(Find(window.contentView, NSButton.class));
        CHECK(Find(window.contentView, NSImageView.class));
      } else {
        CHECK(text.string.length);
      }
      if (page == sp::Page::kLicenses) {
        CHECK(!Find(window.contentView, NSPopUpButton.class));
        int index = 0;
        for (auto id : {loc::Id::kThirdPartyLicense, loc::Id::kRustNav,
                        loc::Id::kOwnLicense}) {
          auto* b = FindButton(window.contentView, id);
          CHECK(b);
          [NSApp sendAction:b.action to:b.target from:b];
          int notice = index == 0 ? 1 : index == 1 ? 2 : 0;
          CHECK([text.string isEqual:@(sp::NoticeText(notice).c_str())]);
          ++index;
        }
        auto* search =
            (NSSearchField*)Find(window.contentView, NSSearchField.class);
        CHECK(search);
        search.stringValue = @"Redistribution";
        [NSApp sendAction:search.action to:search.target from:search];
        CHECK(text.selectedRange.length);
      }
      [window display];
      if (argc > 1) {
        auto rect = window.contentView.bounds;
        NSBitmapImageRep* bitmap =
            [window.contentView bitmapImageRepForCachingDisplayInRect:rect];
        CHECK(bitmap);
        [window.contentView cacheDisplayInRect:rect toBitmapImageRep:bitmap];
        NSString* path = [@(UNSAFE_BUFFERS(argv[1]))
            stringByAppendingPathComponent:
                [NSString
                    stringWithFormat:@"mac-%d-en.png", static_cast<int>(page)]];
        CHECK([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                    properties:@{}] writeToFile:path
                                                     atomically:YES]);
      }
      CHECK(loc::SetLanguage(loc::Language::kChinese));
      Pump(0.6);
      CHECK([window.title isEqual:@(sp::PageTitle(page).c_str())]);
      [window.contentView layoutSubtreeIfNeeded];
      CHECK_GE(window.contentView.bounds.size.height, 380);
      if (page == sp::Page::kAbout) {
        CHECK_GE(window.contentView.bounds.size.width, 480);
      }
      [window display];
      if (argc > 1) {
        auto rect = window.contentView.bounds;
        NSBitmapImageRep* bitmap =
            [window.contentView bitmapImageRepForCachingDisplayInRect:rect];
        CHECK(bitmap);
        [window.contentView cacheDisplayInRect:rect toBitmapImageRep:bitmap];
        NSString* path = [@(UNSAFE_BUFFERS(argv[1]))
            stringByAppendingPathComponent:
                [NSString
                    stringWithFormat:@"mac-%d.png", static_cast<int>(page)]];
        CHECK([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                    properties:@{}] writeToFile:path
                                                     atomically:YES]);
      }
      if (page == sp::Page::kConnection || page == sp::Page::kDiagnostics) {
        auto* b = FindButton(window.contentView, page == sp::Page::kConnection
                                                     ? loc::Id::kMoreInformation
                                                     : loc::Id::kPreviewExport);
        CHECK(b);
        CHECK(text.enclosingScrollView.hidden);
        NSString* before = text.string;
        [NSApp sendAction:b.action to:b.target from:b];
        Pump(.1);
        CHECK(!text.enclosingScrollView.hidden);
        if (page == sp::Page::kDiagnostics) {
          CHECK([text.string isEqual:before]);
        }
        if (argc > 1) {
          auto rect = window.contentView.bounds;
          auto* bitmap =
              [window.contentView bitmapImageRepForCachingDisplayInRect:rect];
          CHECK(bitmap);
          [window.contentView cacheDisplayInRect:rect toBitmapImageRep:bitmap];
          NSString* path = [@(UNSAFE_BUFFERS(argv[1]))
              stringByAppendingPathComponent:
                  [NSString stringWithFormat:@"mac-%d-expanded.png",
                                             static_cast<int>(page)]];
          CHECK([[bitmap representationUsingType:NSBitmapImageFileTypePNG
                                      properties:@{}] writeToFile:path
                                                       atomically:YES]);
        }
        [NSApp sendAction:b.action to:b.target from:b];
        Pump(.05);
        CHECK(text.enclosingScrollView.hidden);
      }
      [window close];
      Pump(0.01);
      CHECK(loc::SetLanguage(loc::Language::kEnglish));
    }
    puts("PASS AppKit support menus, offline notices, language changes and "
         "native windows");
  }
}
