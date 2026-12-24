#import <AppKit/AppKit.h>

#include <cstdio>
#include <cstdlib>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/path_service.h"
#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/shared/conversation.h"
#import "remote_desktop/shared/mac/conversation_panel.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace {
NSView* Find(NSView* root, NSString* value) {
  if ([root isKindOfClass:NSTextField.class] &&
      [[(NSTextField*)root stringValue] isEqual:value]) {
    return root;
  }
  if ([root isKindOfClass:NSButton.class] &&
      [[(NSButton*)root title] isEqual:value]) {
    return root;
  }
  for (NSView* child in root.subviews) {
    if (NSView* found = Find(child, value)) {
      return found;
    }
  }
  return nil;
}
NSRect CheckActionFits(NSView* cardBody, NSString* title) {
  NSButton* button = (NSButton*)Find(cardBody.superview, title);
  EXPECT_TRUE(button && !button.hidden);
  EXPECT_GT(button.fittingSize.width, 0);
  EXPECT_GE(NSWidth(button.frame), ceil(button.fittingSize.width));
  EXPECT_LE(NSMaxX(button.frame), NSMaxX(cardBody.frame) + 1);
  return button.frame;
}

// Opt in on an unlocked test desktop. Only the test's own windows participate.
void CheckViewerFocus(WRDConversationPanel* panel, NSWindow* chat) {
  auto make_window = [] {
    NSWindow* window =
        [[NSWindow alloc] initWithContentRect:NSMakeRect(50, 50, 240, 160)
                                    styleMask:NSWindowStyleMaskTitled
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    window.releasedWhenClosed = NO;
    return window;
  };
  NSWindow* viewer = make_window();
  panel.viewerWindow = viewer;
  NSTextView* target =
      [[NSTextView alloc] initWithFrame:viewer.contentView.bounds];
  [viewer.contentView addSubview:target];
  [viewer makeKeyAndOrderFront:nil];
  EXPECT_TRUE([viewer makeFirstResponder:target]);
  if (@available(macOS 14.0, *)) {
    [NSApp activate];
  } else {
    [NSApp activateIgnoringOtherApps:YES];
  }
  NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:3];
  while (!viewer.isKeyWindow && deadline.timeIntervalSinceNow > 0) {
    NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                        untilDate:deadline
                                           inMode:NSDefaultRunLoopMode
                                          dequeue:YES];
    if (event) {
      [NSApp sendEvent:event];
    }
    [NSApp updateWindows];
  }
  EXPECT_TRUE(viewer.isKeyWindow && NSApp.isActive);
  for (int i = 0; i < 2; ++i) {
    [panel show];
    EXPECT_TRUE(chat.isKeyWindow && !viewer.isKeyWindow);
    [chat performClose:nil];
    EXPECT_TRUE(!chat.isVisible && viewer.isKeyWindow);
    EXPECT_TRUE(viewer.firstResponder == target);
  }

  [panel show];
  NSWindow* other = make_window();
  [other makeKeyAndOrderFront:nil];
  EXPECT_TRUE(other.isKeyWindow);
  [chat performClose:nil];
  EXPECT_TRUE(other.isKeyWindow && !chat.isVisible);
  [other close];

  [panel show];
  [viewer orderOut:nil];
  [chat performClose:nil];
  EXPECT_TRUE(!viewer.isVisible && !viewer.isKeyWindow);
  panel.viewerWindow = nil;
  [viewer close];
  std::puts("PASS AppKit chat close, Viewer key window and focus isolation");
}
}  // namespace

TEST(MacConversationTest, MessageTransferAndFocus) {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  EXPECT_TRUE(profile.CreateUniqueTempDir());
  EXPECT_TRUE(
      base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
  EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  @autoreleasepool {
    [NSApplication sharedApplication];
    const bool host = std::getenv("WRD_TEST_HOST") != nullptr;
    const bool focus = std::getenv("WRD_TEST_VIEWER_FOCUS") != nullptr;
    EXPECT_TRUE(!focus || !host);
    [NSApp setActivationPolicy:focus ? NSApplicationActivationPolicyRegular
                                     : NSApplicationActivationPolicyProhibited];
    if (focus) {
      [NSApp finishLaunching];
    }
    auto noop = base::BindRepeating([] {});
    WRDConversationPanel* panel =
        host ? [[WRDConversationPanel alloc] initForHostWithSendFile:noop]
             : [[WRDConversationPanel alloc] initWithSendFile:noop];
    NSWindow* window =
        [NSApp.windows
            filteredArrayUsingPredicate:[NSPredicate
                                            predicateWithFormat:@"title == %@",
                                                                @"会话沟通"]]
            .firstObject;
    EXPECT_TRUE(window);
    auto& model = remote_desktop::Conversation::Get();
    model.SetSender(base::BindRepeating([](std::string) {}));
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(!window.isVisible);
    if (focus) {
      CheckViewerFocus(panel, window);
      return;
    }
    model.Incoming(1, "窗口打开了");
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(window.isVisible && !window.isKeyWindow);
    [panel close];
    EXPECT_TRUE(model.Send("请导出日志"));
    model.Delivered(1);
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(!window.isVisible);
    bool picked = false;
    auto accept =
        base::BindRepeating([](bool* value) { *value = true; }, &picked);
    auto id = model.StartFile(false, "运行日志.txt", 24, accept, noop);
    [panel refreshCanSendFile:YES];

    EXPECT_TRUE(window.isVisible && !picked);
    NSView* root = window.contentView;
    NSView* incoming = Find(root, @"窗口打开了");
    NSView* outgoing = Find(root, @"请导出日志");
    NSView* file = Find(root, @"运行日志.txt\n24 字节\n等待接收");
    EXPECT_TRUE(incoming && outgoing && file && Find(root, @"今天"));
    EXPECT_TRUE(NSMinX(incoming.frame) < NSMinX(outgoing.frame));
    remote_desktop::Conversation::View view;
    EXPECT_TRUE(model.Read(0, &view));
    NSString* caption =
        [NSString stringWithUTF8String:view.entries[1].Caption().c_str()];
    NSView* time = Find(root, caption);
    EXPECT_TRUE([caption hasSuffix:@" · 已送达"] && time &&
                time.superview == outgoing.superview);
    EXPECT_TRUE(NSMinY(time.frame) >= NSMaxY(outgoing.frame));
    NSButton* button = (NSButton*)Find(file.superview, @"选择保存位置…");
    EXPECT_TRUE(button && !button.hidden);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kEnglish));
    [panel refreshCanSendFile:YES];
    NSRect save = CheckActionFits(file, @"Save as…");
    NSRect decline = CheckActionFits(file, @"Decline");
    EXPECT_LT(NSMaxX(save), NSMinX(decline));
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kChinese));
    [panel refreshCanSendFile:YES];
    [button performClick:nil];
    EXPECT_EQ(picked, !host);
    model.FileStatus(id, {remote_desktop::l10n::Id::kByteCount, "50%  12 / 24"},
                     remote_desktop::Conversation::FilePhase::kTransferring,
                     50);
    [panel close];
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(!window.isVisible);
    model.Incoming(2, "好的");
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(window.isVisible);
    NSProgressIndicator* progress = nil;
    for (NSView* child in file.superview.subviews) {
      if ([child isKindOfClass:NSProgressIndicator.class]) {
        progress = (NSProgressIndicator*)child;
      }
    }
    EXPECT_TRUE(progress && !progress.hidden && progress.doubleValue == 50);
    EXPECT_TRUE(Find(root, @"运行日志.txt\n24 字节\n50%  12 / 24 字节") ==
                file);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kEnglish));
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(Find(root, @"运行日志.txt\n24 bytes\n50%  12 / 24 bytes") ==
                file);
    EXPECT_TRUE(Find(root, @"Today") && Find(root, @"窗口打开了") == incoming);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kChinese));
    model.FileStatus(id, remote_desktop::l10n::Id::kSaved,
                     remote_desktop::Conversation::FilePhase::kSaved);
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(progress.hidden);
    EXPECT_TRUE(Find(root, @"运行日志.txt\n24 字节\n已保存") == file &&
                button.hidden);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kEnglish));
    auto transfer = model.StartFile(true, {}, 0, {}, noop);
    model.FileName(transfer, "a", 1);
    [panel refreshCanSendFile:YES];
    NSView* shortBody = Find(root, @"a\n1 byte\nWaiting for the recipient");
    EXPECT_TRUE(shortBody);
    CheckActionFits(shortBody, @"Cancel transfer");
    [panel close];
    std::puts("PASS AppKit message sides, caption geometry, file card identity "
              "and local actions");
  }
}
