#import <AppKit/AppKit.h>

#include <utility>
#include "base/strings/sys_string_conversions.h"
#include "base/timer/timer.h"
#include "remote_desktop/viewer/text_clipboard.h"

namespace remote_desktop {
namespace {

class MacClipboard final : public TextClipboard {
 public:
  explicit MacClipboard(OnCopy copy) : copy_(std::move(copy)) {
    change_ = NSPasteboard.generalPasteboard.changeCount;
    timer_.Start(FROM_HERE, base::Milliseconds(250), this, &MacClipboard::Poll);
  }

  void Write(std::string_view text) override {
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    [board clearContents];
    [board setString:base::SysUTF8ToNSString(text)
             forType:NSPasteboardTypeString];
    change_ = board.changeCount;
  }

 private:
  void Poll() {
    NSPasteboard* board = NSPasteboard.generalPasteboard;
    if (board.changeCount == change_)
      return;
    change_ = board.changeCount;
    NSString* text = [board stringForType:NSPasteboardTypeString];
    if (text && [text lengthOfBytesUsingEncoding:NSUTF8StringEncoding] <=
                    kMaxClipboardBytes)
      copy_.Run(base::SysNSStringToUTF8(text));
  }

  OnCopy copy_;
  NSInteger change_;
  base::RepeatingTimer timer_;
};

}  // namespace

std::unique_ptr<TextClipboard> TextClipboard::Create(OnCopy copy) {
  return std::make_unique<MacClipboard>(std::move(copy));
}
}  // namespace remote_desktop
