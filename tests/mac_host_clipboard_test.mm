#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "base/at_exit.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "remote_desktop/host/text_clipboard.h"
#include "remoting/base/constants.h"
#include "remoting/host/clipboard.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/clipboard_stub.h"

namespace {
void WaitForChanges() {
  base::RunLoop loop;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, loop.QuitClosure(), base::Milliseconds(1250));
  loop.Run();
}

class Copies final : public remoting::protocol::ClipboardStub {
 public:
  void InjectClipboardEvent(
      const remoting::protocol::ClipboardEvent& event) override {
    texts.push_back(event.data());
  }
  std::vector<std::string> texts;
};

bool Check(NSPasteboard* board) {
  auto clipboard = remote_desktop::CreateHostTextClipboard();
  auto receiver = std::make_unique<Copies>();
  auto& texts = receiver->texts;
  clipboard->Start(std::move(receiver));
  NSString* a = @"控制端 A\n第二行🙂";
  NSString* b = @"被控端 B\n另一次复制";
  remoting::protocol::ClipboardEvent event;
  event.set_mime_type(remoting::kMimeTypeTextUtf8);
  event.set_data(a.UTF8String);
  clipboard->InjectClipboardEvent(event);
  WaitForChanges();
  if (![[board stringForType:NSPasteboardTypeString] isEqual:a] ||
      !texts.empty()) {
    return false;
  }

  std::vector<std::string> expected;
  for (NSString* value in @[ b, a, a ]) {
    [board clearContents];
    if (![board setString:value forType:NSPasteboardTypeString]) {
      return false;
    }
    WaitForChanges();
    expected.emplace_back(value.UTF8String);
    if (texts != expected) {
      return false;
    }
  }
  return true;
}
}  // namespace

int main() {
  @autoreleasepool {
    base::AtExitManager exit;
    base::SingleThreadTaskExecutor runner(base::MessagePumpType::UI);
    // Exercise the production adapter on a real, uniquely named test
    // pasteboard.
    NSPasteboard* board = [NSPasteboard pasteboardWithUniqueName];
    Method method = class_getClassMethod([NSPasteboard class],
                                         @selector(generalPasteboard));
    IMP substitute = imp_implementationWithBlock(^NSPasteboard*(id) {
      return board;
    });
    IMP original = method_setImplementation(method, substitute);
    bool passed = [NSPasteboard generalPasteboard] == board && Check(board);
    method_setImplementation(method, original);
    imp_removeBlock(substitute);
    [board releaseGlobally];
    if (passed) {
      std::puts(
          "PASS Mac native pasteboard: remote A, local B/A/A, zero echoes");
    }
    return passed ? 0 : 1;
  }
}
