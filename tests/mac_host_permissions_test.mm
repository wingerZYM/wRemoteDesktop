#import <AppKit/AppKit.h>

#include "testing/gtest/include/gtest/gtest.h"

#include <cstdio>
#include <cstdlib>

#include "remote_desktop/app/mac/launcher.h"
#include "remote_desktop/host/mac/host_platform.h"

#include "base/base_paths_mac.h"
#include "base/check.h"
#include "base/files/scoped_temp_dir.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace {

NSButton* FindButton(NSView* view, NSString* title) {
  if ([view isKindOfClass:NSButton.class] &&
      [((NSButton*)view).title isEqualToString:title])
    return (NSButton*)view;
  for (NSView* child in view.subviews) {
    if (NSButton* button = FindButton(child, title))
      return button;
  }
  return nil;
}

void CollectLabels(NSView* view, NSMutableString* text) {
  if ([view isKindOfClass:NSTextField.class])
    [text appendFormat:@"%@\n", ((NSTextField*)view).stringValue];
  if ([view isKindOfClass:NSTextView.class])
    [text appendFormat:@"%@\n", ((NSTextView*)view).string];
  for (NSView* child in view.subviews)
    CollectLabels(child, text);
}

void Fail(NSString* reason) {
  NSLog(@"%@", reason);
  std::exit(1);
}

void CheckPermissionsButton() {
  for (NSWindow* window in NSApp.windows) {
    NSButton* check = FindButton(window.contentView, @(Tr(Id::kCheckPermissions)));
    if (!check)
      continue;
    [check performClick:nil];
    NSWindow* sheet = window.attachedSheet;
    if (!sheet)
      Fail(@"点击后没有打开权限面板");
    NSMutableString* labels = [NSMutableString string];
    CollectLabels(sheet.contentView, labels);
    const bool english = loc::EffectiveLanguage() == loc::Language::kEnglish;
    for (NSString* expected in @[
           @(Tr(Id::kPermissionsTitle)), NSUserName(),
           english ? @"Desktop available: Unavailable" : @"可共享的前台桌面：不可用",
           [NSString stringWithFormat:@"%@%@", english ? @"Screen Recording: " : @"屏幕录制：",
              @(Tr(remote_desktop::HasScreenPermission() ? Id::kGranted : Id::kNotGranted))],
           [NSString stringWithFormat:@"%@%@", english ? @"Accessibility: " : @"辅助功能：",
              @(Tr(remote_desktop::HasInputPermission() ? Id::kGranted : Id::kNotGranted))]
         ]) {
      if (![labels containsString:expected]) Fail(expected);
    }
    for (NSString* title in @[ @(Tr(Id::kDone)), @(Tr(Id::kScreenSettings)), @(Tr(Id::kAccessibilitySettings)) ]) {
      if (!FindButton(sheet.contentView, title).enabled)
        Fail([@"权限面板缺少可用按钮：" stringByAppendingString:title]);
    }
    std::puts("PASS Host permission button opens a sheet with desktop, permissions and settings");
    std::exit(0);
  }
  Fail(@"未找到 Host 权限检查按钮");
}

}  // namespace

void CheckMacFixture();

TEST(MacDesktopTest, HostPermissions) {
  CheckMacFixture();
}

int RunMacFixture(int argc, char** argv) {
  @autoreleasepool {
    base::ScopedTempDir profile;
    if (const char* language = std::getenv("WRD_TEST_UI_LANGUAGE")) {
      CHECK(profile.CreateUniqueTempDir());
      CHECK(base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
      CHECK(loc::SetLanguage(std::string_view(language) == "en" ? loc::Language::kEnglish :
                             loc::Language::kChinese));
    }
    if (!remote_desktop::HasMacGraphicSession() || remote_desktop::HasMacDesktop()) {
      NSLog(@"Requires a logged-in GUI session without a shareable desktop");
      return 77;
    }
    dispatch_async(dispatch_get_main_queue(), ^{ CheckPermissionsButton(); });
    return remote_desktop::RunMacDesktop(argc, argv, remote_desktop::MacRole::kHost);
  }
}
