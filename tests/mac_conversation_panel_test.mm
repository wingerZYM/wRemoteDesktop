#include "base/files/scoped_temp_dir.h"
#include "remote_desktop/app/l10n/language.h"
#include "base/path_service.h"
#include "base/base_paths_mac.h"
#include "base/at_exit.h"
#import <AppKit/AppKit.h>

#include <cstdio>
#include <cstdlib>

#include "base/check.h"
#include "base/functional/bind.h"
#include "remote_desktop/shared/conversation.h"
#import "remote_desktop/shared/mac/conversation_panel.h"

namespace {
NSView* Find(NSView* root, NSString* value) {
  if ([root isKindOfClass:NSTextField.class] &&
      [[(NSTextField*)root stringValue] isEqual:value])
    return root;
  if ([root isKindOfClass:NSButton.class] &&
      [[(NSButton*)root title] isEqual:value])
    return root;
  for (NSView* child in root.subviews) {
    if (NSView* found = Find(child, value))
      return found;
  }
  return nil;
}
NSRect CheckActionFits(NSView* cardBody, NSString* title) {
  NSButton* button = (NSButton*)Find(cardBody.superview, title);
  CHECK(button && !button.hidden);
  CHECK_GT(button.fittingSize.width, 0);
  CHECK_GE(NSWidth(button.frame), ceil(button.fittingSize.width));
  CHECK_LE(NSMaxX(button.frame), NSMaxX(cardBody.frame) + 1);
  return button.frame;
}
}  // namespace

int main() {
  base::AtExitManager exit;
  base::ScopedTempDir profile;
  CHECK(profile.CreateUniqueTempDir());
  CHECK(base::PathService::Override(base::DIR_APP_DATA, profile.GetPath()));
  CHECK(remote_desktop::l10n::SetLanguage(
      remote_desktop::l10n::Language::kChinese));
  @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    const bool host = std::getenv("WRD_TEST_HOST") != nullptr;
    auto noop = base::BindRepeating([] {});
    WRDConversationPanel* panel = host ? [[WRDConversationPanel alloc] initForHostWithSendFile:noop]
                                       : [[WRDConversationPanel alloc] initWithSendFile:noop];
    NSWindow* window = [NSApp.windows filteredArrayUsingPredicate:
        [NSPredicate predicateWithFormat:@"title == %@", @"会话沟通"]].firstObject;
    CHECK(window);
    auto& model = remote_desktop::Conversation::Get();
    model.SetSender(base::BindRepeating([](std::string) {}));
    [panel refreshCanSendFile:YES];
    CHECK(!window.isVisible);
    model.Incoming(1, "窗口打开了");
    [panel refreshCanSendFile:YES];
    CHECK(window.isVisible && !window.isKeyWindow);
    [panel close];
    CHECK(model.Send("请导出日志"));
    model.Delivered(1);
    [panel refreshCanSendFile:YES];
    CHECK(!window.isVisible);
    bool picked = false;
    auto accept = base::BindRepeating([](bool* value) { *value = true; }, &picked);
    auto id = model.StartFile(false, "运行日志.txt", 24, accept, noop);
    [panel refreshCanSendFile:YES];

    CHECK(window.isVisible && !picked);
    NSView* root = window.contentView;
    NSView* incoming = Find(root, @"窗口打开了");
    NSView* outgoing = Find(root, @"请导出日志");
    NSView* file = Find(root, @"运行日志.txt\n24 字节\n等待接收");
    CHECK(incoming && outgoing && file && Find(root, @"今天"));
    CHECK(NSMinX(incoming.frame) < NSMinX(outgoing.frame));
    remote_desktop::Conversation::View view;
    CHECK(model.Read(0, &view));
    NSString* caption = [NSString stringWithUTF8String:view.entries[1].Caption().c_str()];
    NSView* time = Find(root, caption);
    CHECK([caption hasSuffix:@" · 已送达"] && time && time.superview == outgoing.superview);
    CHECK(NSMinY(time.frame) >= NSMaxY(outgoing.frame));
    NSButton* button = (NSButton*)Find(file.superview, @"选择保存位置…");
    CHECK(button && !button.hidden);
    CHECK(remote_desktop::l10n::SetLanguage(remote_desktop::l10n::Language::kEnglish));
    [panel refreshCanSendFile:YES];
    NSRect save = CheckActionFits(file, @"Save as…");
    NSRect decline = CheckActionFits(file, @"Decline");
    CHECK_LT(NSMaxX(save), NSMinX(decline));
    CHECK(remote_desktop::l10n::SetLanguage(remote_desktop::l10n::Language::kChinese));
    [panel refreshCanSendFile:YES];
    [button performClick:nil];
    CHECK_EQ(picked, !host);
    model.FileStatus(id, {remote_desktop::l10n::Id::kByteCount, "50%  12 / 24"},
                     remote_desktop::Conversation::FilePhase::kTransferring, 50);
    [panel close];
    [panel refreshCanSendFile:YES];
    CHECK(!window.isVisible);
    model.Incoming(2, "好的");
    [panel refreshCanSendFile:YES];
    CHECK(window.isVisible);
    NSProgressIndicator* progress = nil;
    for (NSView* child in file.superview.subviews)
      if ([child isKindOfClass:NSProgressIndicator.class])
        progress = (NSProgressIndicator*)child;
    CHECK(progress && !progress.hidden && progress.doubleValue == 50);
    CHECK(Find(root, @"运行日志.txt\n24 字节\n50%  12 / 24 字节") == file);
    CHECK(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kEnglish));
    [panel refreshCanSendFile:YES];
    CHECK(Find(root, @"运行日志.txt\n24 bytes\n50%  12 / 24 bytes") == file);
    CHECK(Find(root, @"Today") && Find(root, @"窗口打开了") == incoming);
    CHECK(remote_desktop::l10n::SetLanguage(
        remote_desktop::l10n::Language::kChinese));
    model.FileStatus(id, remote_desktop::l10n::Id::kSaved,
                     remote_desktop::Conversation::FilePhase::kSaved);
    [panel refreshCanSendFile:YES];
    CHECK(progress.hidden);
    CHECK(Find(root, @"运行日志.txt\n24 字节\n已保存") == file && button.hidden);
    CHECK(remote_desktop::l10n::SetLanguage(remote_desktop::l10n::Language::kEnglish));
    auto transfer = model.StartFile(true, {}, 0, {}, noop);
    model.FileName(transfer, "a", 1);
    [panel refreshCanSendFile:YES];
    NSView* shortBody = Find(root, @"a\n1 byte\nWaiting for the recipient");
    CHECK(shortBody);
    CheckActionFits(shortBody, @"Cancel transfer");
    [panel close];
    std::puts("PASS AppKit message sides, caption geometry, file card identity and local actions");
  }
}
