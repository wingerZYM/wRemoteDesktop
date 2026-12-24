#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "base/at_exit.h"
#include "base/base_paths_mac.h"
#include "base/command_line.h"
#include "base/files/scoped_temp_dir.h"
#include "base/memory/raw_ref.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "remote_desktop/app/settings/preferences.h"
#include "remote_desktop/host/text_clipboard.h"
#include "remoting/base/constants.h"
#include "remoting/host/clipboard.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/clipboard_stub.h"
#include "testing/gtest/include/gtest/gtest.h"

// SSH sessions can lack a pasteboard server. Exercise the same adapter and
// timer against an in-process board only when explicitly requested.
@interface TestTextBoard : NSObject
@property(nonatomic, copy) NSString* text;
@property(nonatomic) NSInteger changeCount;
@end

@implementation TestTextBoard
@synthesize text = _text;
@synthesize changeCount = _changeCount;

- (NSInteger)clearContents {
  self.text = nil;
  self.changeCount += 1;
  return self.changeCount;
}
- (BOOL)setString:(NSString*)text forType:(NSPasteboardType)type {
  self.text = text;
  return YES;
}
- (NSString*)stringForType:(NSPasteboardType)type {
  return self.text;
}
@end

namespace {
namespace prefs = remote_desktop::prefs;
int accesses = 0;

void WaitForChanges() {
  base::RunLoop loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), base::Milliseconds(1250));
  loop.Run();
}

class Copies final : public remoting::protocol::ClipboardStub {
 public:
  explicit Copies(std::vector<std::string>& texts) : texts_(texts) {}
  void InjectClipboardEvent(
      const remoting::protocol::ClipboardEvent& event) override {
    texts_->push_back(event.data());
  }

 private:
  raw_ref<std::vector<std::string>> texts_;
};

bool Check(NSPasteboard* board) {
  const auto& policy = prefs::Session();
  std::vector<std::string> texts;
  accesses = 0;
  auto clipboard = remote_desktop::CreateHostTextClipboard();
  clipboard->Start(std::make_unique<Copies>(texts));
  WaitForChanges();
  if ((accesses > 0) != policy.send_text()) {
    return false;
  }
  NSString* a = @"控制端 A\n第二行🙂";
  NSString* b = @"被控端 B\n另一次复制";
  remoting::protocol::ClipboardEvent event;
  event.set_mime_type(remoting::kMimeTypeTextUtf8);
  event.set_data(a.UTF8String);
  accesses = 0;
  clipboard->InjectClipboardEvent(event);
  WaitForChanges();
  if ([[board stringForType:NSPasteboardTypeString] isEqual:a] !=
          policy.receive_text() ||
      !texts.empty() ||
      (!policy.send_text() && !policy.receive_text() && accesses)) {
    return false;
  }

  std::vector<std::string> expected;
  for (NSString* value in @[ b, a, a ]) {
    [board clearContents];
    if (![board setString:value forType:NSPasteboardTypeString]) {
      return false;
    }
    accesses = 0;
    WaitForChanges();
    if (policy.send_text()) {
      expected.emplace_back(value.UTF8String);
    }
    if (texts != expected || (!policy.send_text() && accesses)) {
      return false;
    }
  }
  clipboard.reset();
  accesses = 0;
  WaitForChanges();
  return accesses == 0;
}
}  // namespace

static int RunClipboard() {
  @autoreleasepool {
    base::AtExitManager exit;
    const auto mode =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII("mode");
    base::ScopedTempDir profile;
    if (!profile.CreateUniqueTempDir() ||
        !base::PathService::Override(base::DIR_APP_DATA, profile.GetPath())) {
      return 1;
    }
    prefs::Values settings;
    if (mode == "send") {
      settings[prefs::kClipboard] = 1;
    } else if (mode == "receive") {
      settings[prefs::kClipboard] = 2;
    } else if (mode == "off") {
      settings[prefs::kClipboard] = 3;
    } else if (!mode.empty() && mode != "both") {
      return 2;
    }
    if (prefs::Save({}, settings) != prefs::Result::kOk ||
        prefs::Session() != settings) {
      return 1;
    }
    base::SingleThreadTaskExecutor runner(base::MessagePumpType::UI);
    const bool memory =
        base::CommandLine::ForCurrentProcess()->HasSwitch("in-memory");
    NSPasteboard* board = memory ? (id)[[TestTextBoard alloc] init]
                                 : [NSPasteboard pasteboardWithUniqueName];
    if (!board || ![board setString:@"probe" forType:NSPasteboardTypeString] ||
        ![[board stringForType:NSPasteboardTypeString] isEqual:@"probe"]) {
      if (!memory) {
        [board releaseGlobally];
      }
      std::puts("SKIP private pasteboard unavailable");
      return memory ? 1 : 77;
    }
    [board clearContents];
    Method method = class_getClassMethod([NSPasteboard class],
                                         @selector(generalPasteboard));
    IMP substitute = imp_implementationWithBlock(^NSPasteboard*(id) {
      ++accesses;
      return board;
    });
    IMP original = method_setImplementation(method, substitute);
    bool passed = [NSPasteboard generalPasteboard] == board && Check(board);
    method_setImplementation(method, original);
    imp_removeBlock(substitute);
    if (!memory) {
      [board releaseGlobally];
    }
    if (passed) {
      if (memory) {
        std::puts("PASS in-memory board");
      } else {
        std::puts("PASS named board");
      }
      std::puts("PASS Mac private pasteboard permissions, echo and listener "
                "lifetime");
    }
    return passed ? 0 : 1;
  }
}

TEST(MacHostClipboard, PermissionsEchoAndListener) {
  int result = RunClipboard();
  if (result == 77) {
    GTEST_SKIP() << "Private pasteboard unavailable";
  }
  EXPECT_EQ(result, 0);
}

int main(int argc, char** argv) {
  testing::InitGoogleTest(&argc, argv);
  base::CommandLine::Init(argc, argv);
  int result = RUN_ALL_TESTS();
  return result == 0 && testing::UnitTest::GetInstance()->skipped_test_count()
             ? 77
             : result;
}
