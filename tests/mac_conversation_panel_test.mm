#import <AppKit/AppKit.h>

#include <cstdio>
#include <cstdlib>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/files/file_util.h"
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

void CheckActionsCentered(NSView* body, NSRect actions) {
  // The track spans the content area, including the file icon.
  for (NSView* child in body.superview.subviews) {
    if ([child isKindOfClass:NSProgressIndicator.class]) {
      EXPECT_GT(NSWidth(child.frame), 0);
      EXPECT_NEAR(NSMidX(actions), NSMidX(child.frame), 0.5);
      return;
    }
  }
  FAIL() << "Missing file progress indicator";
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
    CheckActionsCentered(file, NSUnionRect(save, decline));
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kChinese));
    [panel refreshCanSendFile:YES];
    [button performClick:nil];
    EXPECT_EQ(picked, !host);
    model.FileProgress(id, 12, 24, 1024);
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
    EXPECT_TRUE(Find(root, @"运行日志.txt\n传输中 50% · 1.0 KiB/s\n12 B / 24 B") ==
                file);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kEnglish));
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(Find(root, @"运行日志.txt\nTransferring 50% · 1.0 KiB/s\n12 B / 24 B") ==
                file);
    if (!host) {
      CheckActionsCentered(file, CheckActionFits(file, @"Cancel transfer"));
    }
    EXPECT_TRUE(Find(root, @"Today") && Find(root, @"窗口打开了") == incoming);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kChinese));
    model.FileStatus(id, remote_desktop::l10n::Id::kSavingFile,
                     remote_desktop::Conversation::FilePhase::kSaving);
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(progress.hidden && button.hidden);
    EXPECT_TRUE(Find(root, @"运行日志.txt\n24 字节\n正在保存…") == file);
    auto path = profile.GetPath().AppendASCII("renamed.txt");
    ASSERT_TRUE(base::WriteFile(path, "test"));
    model.FileStatus(id, remote_desktop::l10n::Id::kSaved,
                     remote_desktop::Conversation::FilePhase::kSaved, 0, path);
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(progress.hidden && !button.hidden);
    EXPECT_TRUE(Find(root, @"renamed.txt\n24 字节\n已保存") == file);
    CheckActionsCentered(file, CheckActionFits(file, @"在文件夹中显示"));
    NSButton* reveal = (NSButton*)Find(root, @"在文件夹中显示");
    ASSERT_TRUE(base::DeleteFile(path));
    [reveal sendAction:reveal.action to:reveal.target];
    [panel refreshCanSendFile:YES];
    EXPECT_FALSE(reveal.hidden);
    model.RevealFile(id, [](const base::FilePath&) {
      ADD_FAILURE();
      return false;
    });
    [panel refreshCanSendFile:YES];
    EXPECT_TRUE(reveal.hidden);
    EXPECT_TRUE(Find(root, @"renamed.txt\n24 字节\n已保存，文件可能已移动或删除") == file);
    EXPECT_TRUE(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kEnglish));
    auto transfer = model.StartFile(true, {}, 0, {}, noop);
    model.FileName(transfer, "a", 1);
    [panel refreshCanSendFile:YES];
    NSView* shortBody = Find(root, @"a\n1 byte\nWaiting for the recipient");
    EXPECT_TRUE(shortBody);
    CheckActionsCentered(shortBody,
                         CheckActionFits(shortBody, @"Cancel transfer"));
    [panel close];
    std::puts("PASS AppKit message sides, caption geometry, file card identity "
              "and local actions");
  }
}
