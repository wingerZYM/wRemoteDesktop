#include "remote_desktop/app/l10n/language.h"
#import "remote_desktop/shared/mac/conversation_panel.h"

#include <algorithm>

#include "remote_desktop/shared/conversation_style.h"

#import "remote_desktop/shared/mac/local_action.h"
#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "base/threading/sequence_bound.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/sys_string_conversions.h"
#include "remote_desktop/shared/conversation.h"

using remote_desktop::l10n::Id;
namespace remote_desktop {
namespace {
class FilePicker final : public UploadDialog {
 public:
  ~FilePicker() override {
    weak_.InvalidateWeakPtrs();
    if (panel_)
      [panel_ cancel:nil];
  }

  void Show(bool sender,
            std::string name,
            uint64_t,
            Picked picked,
            base::OnceClosure cancel) override {
    l10n::ReloadLanguageForPrompt();
    picked_ = std::move(picked);
    cancel_ = std::move(cancel);
    if (sender) {
      NSOpenPanel* open = [NSOpenPanel openPanel];
      open.canChooseDirectories = NO;
      open.allowsMultipleSelection = NO;
      panel_ = open;
      panel_.prompt = @(remote_desktop::l10n::Tr(Id::kSend));
    } else {
      panel_ = [NSSavePanel savePanel];
      panel_.nameFieldStringValue = base::SysUTF8ToNSString(name);
      panel_.prompt = @(remote_desktop::l10n::Tr(Id::kSaveIncoming));
      panel_.message = @(remote_desktop::l10n::Tr(Id::kNewNameHint));
    }
    auto weak = weak_.GetWeakPtr();
    [panel_ beginWithCompletionHandler:^(NSModalResponse result) {
      if (!weak)
        return;
      NSURL* url = weak->panel_.URL;
      weak->panel_ = nil;
      if (result == NSModalResponseOK && url.isFileURL) {
        std::move(weak->picked_)
            .Run(base::FilePath(url.fileSystemRepresentation));
      } else {
        std::move(weak->cancel_).Run();
      }
    }];
  }
  void Progress(uint64_t, uint64_t) override {}

 private:
  NSSavePanel* __strong panel_ = nil;
  Picked picked_;
  base::OnceClosure cancel_;
  base::WeakPtrFactory<FilePicker> weak_{this};
};
// The Host's data channel runs on its network thread. Keep AppKit objects,
// including dismissal on disconnect, on the main thread.
class HostFilePicker final : public UploadDialog {
 public:
  explicit HostFilePicker(scoped_refptr<base::SequencedTaskRunner> ui)
      : picker_(std::move(ui)) {}
  void Show(bool sender, std::string name, uint64_t size, Picked picked,
            base::OnceClosure cancel) override {
    picker_.AsyncCall(&FilePicker::Show)
        .WithArgs(sender, std::move(name), size,
                  base::BindPostTaskToCurrentDefault(std::move(picked)),
                  base::BindPostTaskToCurrentDefault(std::move(cancel)));
  }
  void Progress(uint64_t, uint64_t) override {}

 private:
  base::SequenceBound<FilePicker> picker_;
};
}  // namespace

std::unique_ptr<UploadDialog> MakeMacHostUploadDialog(
    scoped_refptr<base::SequencedTaskRunner> ui) {
  return MakeConversationDialog(base::BindRepeating(
      [](scoped_refptr<base::SequencedTaskRunner> runner)
          -> std::unique_ptr<UploadDialog> {
        return std::make_unique<HostFilePicker>(std::move(runner));
      }, std::move(ui)));
}

std::unique_ptr<UploadDialog> MakeMacUploadDialog() {
  return MakeConversationDialog(
      base::BindRepeating([]() -> std::unique_ptr<UploadDialog> {
        return std::make_unique<FilePicker>();
      }));
}
}  // namespace remote_desktop

@interface WRDConversationPanel () <NSTextViewDelegate, NSWindowDelegate>
@end

static NSColor* MessageColor(uint32_t rgb) {
  return [NSColor colorWithSRGBRed:((rgb >> 16) & 255) / 255.0
                            green:((rgb >> 8) & 255) / 255.0
                             blue:(rgb & 255) / 255.0
                            alpha:1];
}

@interface WRDChatRow : NSView
- (instancetype)initWithEntry:(const remote_desktop::Conversation::Entry&)entry
                         host:(BOOL)host;
- (void)update:(const remote_desktop::Conversation::Entry&)entry
          date:(NSString*)date
        accept:(BOOL)accept
        cancel:(BOOL)cancel;
- (CGFloat)arrange:(CGFloat)width;
@end

@implementation WRDChatRow {
  NSTextField *_date, *_body, *_caption;
  NSImageView* _fileIcon;
  NSProgressIndicator* _progress;
  NSButton *_accept, *_cancel;
  NSRect _bubble;
  BOOL _outgoing, _host, _reveal;
  uint64_t _fileId;
  remote_desktop::ConversationColors _light, _dark;
  remote_desktop::Conversation::FilePhase _phase;
}
- (BOOL)isFlipped {
  return YES;
}
- (instancetype)initWithEntry:(const remote_desktop::Conversation::Entry&)entry
                         host:(BOOL)host {
  if ((self = [super initWithFrame:NSZeroRect])) {
    _host = host;
    _outgoing = entry.outgoing();
    _light = remote_desktop::BubbleColors(_outgoing, false);
    _dark = remote_desktop::BubbleColors(_outgoing, true);
    _date = [NSTextField labelWithString:base::SysUTF8ToNSString(entry.date)];
    _date.alignment = NSTextAlignmentCenter;
    _body = [NSTextField wrappingLabelWithString:@""];
    _body.selectable = YES;
    _body.lineBreakMode = NSLineBreakByCharWrapping;
    _caption = [NSTextField labelWithString:@""];
    _caption.alignment = _outgoing ? NSTextAlignmentRight : NSTextAlignmentLeft;
    _date.font = _caption.font =
        [NSFont systemFontOfSize:NSFont.smallSystemFontSize];
    _date.textColor = _caption.textColor = NSColor.secondaryLabelColor;
    [self addSubview:_date];
    [self addSubview:_body];
    [self addSubview:_caption];
    if (entry.kind == remote_desktop::Conversation::Kind::kFile) {
      _fileId = entry.id;
      _fileIcon = [NSImageView
          imageViewWithImage:[NSImage imageNamed:NSImageNameMultipleDocuments]];
      [self addSubview:_fileIcon];
      _progress = [[NSProgressIndicator alloc] initWithFrame:NSZeroRect];
      _progress.indeterminate = NO;
      _progress.controlSize = NSControlSizeSmall;
      _progress.hidden = YES;
      [self addSubview:_progress];
      _accept = [NSButton
          buttonWithTitle:@(remote_desktop::l10n::Tr(Id::kPickDestination))
                   target:self
                   action:@selector(act:)];
      _cancel =
          [NSButton buttonWithTitle:@(remote_desktop::l10n::Tr(Id::kReject))
                             target:self
                             action:@selector(act:)];
      [self addSubview:_accept];
      [self addSubview:_cancel];
    }
  }
  return self;
}
- (void)act:(id)sender {
  if (_reveal && sender == _accept) {
    if (remote_desktop::IsLocalMacAction(NSApp.currentEvent)) {
      remote_desktop::Conversation::Get().RevealFile(
          _fileId, [](const base::FilePath& path) {
            NSURL* url = [NSURL fileURLWithPath:base::SysUTF8ToNSString(path.value())];
            [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[ url ]];
            return true;
          });
    }
    return;
  }
  if (!_host || remote_desktop::IsLocalMacAction(NSApp.currentEvent))
    remote_desktop::Conversation::Get().FileAction(_fileId, sender == _accept);
}
- (void)update:(const remote_desktop::Conversation::Entry&)entry
          date:(NSString*)date
        accept:(BOOL)accept
        cancel:(BOOL)cancel {
  NSString* body = base::SysUTF8ToNSString(entry.Body());
  if (![_body.stringValue isEqualToString:body])
    _body.stringValue = body;
  _caption.stringValue = base::SysUTF8ToNSString(entry.Caption());
  _date.stringValue = date;
  _date.hidden = !date.length;
  _reveal = entry.can_reveal;
  _accept.title = @(remote_desktop::l10n::Tr(
      _reveal ? Id::kShowInFolder : Id::kPickDestination));
  _accept.hidden = !accept && !_reveal;
  _cancel.hidden = !cancel;
  _cancel.title = accept ? @(remote_desktop::l10n::Tr(Id::kReject))
                         : @(remote_desktop::l10n::Tr(Id::kCancelTransfer));
  _phase = entry.file_phase;
  _progress.doubleValue = entry.progress_percent;
  _progress.hidden = _phase != remote_desktop::Conversation::FilePhase::kTransferring;
  [self setNeedsDisplay:YES];
}
- (CGFloat)arrange:(CGFloat)width {
  CGFloat y = _date.hidden ? 0 : 22;
  _date.frame = NSMakeRect(0, 0, width, 18);
  const CGFloat acceptWidth =
      _accept && !_accept.hidden ? ceil(_accept.fittingSize.width) : 0;
  const CGFloat cancelWidth =
      _cancel && !_cancel.hidden ? ceil(_cancel.fittingSize.width) : 0;
  const CGFloat gap = acceptWidth && cancelWidth ? 6 : 0;
  const CGFloat actions = acceptWidth + gap + cancelWidth;
  const CGFloat natural = [_body.cell cellSize].width;
  const CGFloat iconWidth = _fileIcon ? 29 : 0;
  const CGFloat w = std::max(actions + 20, std::min(ceil(natural) + iconWidth + 20,
                                                    floor(width * .78)));
  const CGFloat x = _outgoing ? width - 10 - w : 10;
  const CGFloat inner = std::max<CGFloat>(1, w - 20 - iconWidth);
  const CGFloat h =
      ceil([_body.cell cellSizeForBounds:NSMakeRect(0, 0, inner, CGFLOAT_MAX)]
               .height) +
      2;
  _fileIcon.frame = NSMakeRect(x + 9, y + 7, 23, 23);
  _body.frame = NSMakeRect(x + 10 + iconWidth, y + 7, inner, h);
  const CGFloat progressHeight = _progress && !_progress.hidden ? 12 : 0;
  _progress.frame = NSMakeRect(x + 10, y + h + 8, w - 20, progressHeight);
  _bubble = NSMakeRect(x, y, w, h + 14 + progressHeight + (actions ? 32 : 0));
  const CGFloat actionX = x + floor((w - actions) / 2);
  const CGFloat actionY = y + h + 10 + progressHeight;
  if (acceptWidth)
    _accept.frame = NSMakeRect(actionX, actionY, acceptWidth, 28);
  if (cancelWidth)
    _cancel.frame =
        NSMakeRect(actionX + acceptWidth + gap, actionY, cancelWidth, 28);
  _caption.frame = NSMakeRect(10, NSMaxY(_bubble) + 3, width - 20, 17);
  return NSMaxY(_caption.frame) + 8;
}
- (void)drawRect:(NSRect)dirty {
  const BOOL dark =
      [[self.effectiveAppearance bestMatchFromAppearancesWithNames:@[
        NSAppearanceNameAqua, NSAppearanceNameDarkAqua
      ]] isEqualToString:NSAppearanceNameDarkAqua];
  const auto colors = dark ? _dark : _light;
  const BOOL contrast =
      NSWorkspace.sharedWorkspace.accessibilityDisplayShouldIncreaseContrast;
  [(contrast ? NSColor.textBackgroundColor
             : MessageColor(colors.background)) setFill];
  auto* path =
      [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(_bubble, .5, .5)
                                      xRadius:9
                                      yRadius:9];
  [path fill];
  NSColor* stroke = NSColor.separatorColor;
  if (_fileId && _phase == remote_desktop::Conversation::FilePhase::kSaved)
    stroke = NSColor.systemGreenColor;
  if (_fileId && _phase == remote_desktop::Conversation::FilePhase::kFailed)
    stroke = NSColor.systemRedColor;
  [(contrast ? NSColor.labelColor : stroke) setStroke];
  [path stroke];
}
@end

@interface WRDTranscript : NSView
- (void)arrange;
@end
@implementation WRDTranscript
- (BOOL)isFlipped {
  return YES;
}
- (void)setFrameSize:(NSSize)size {
  BOOL resized = self.frame.size.width != size.width;
  [super setFrameSize:size];
  if (resized)
    [self arrange];
}
- (void)arrange {
  const CGFloat width = self.frame.size.width;
  if (width <= 0)
    return;
  CGFloat y = 8;
  for (WRDChatRow* row in self.subviews) {
    const CGFloat height = [row arrange:width];
    row.frame = NSMakeRect(0, y, width, height);
    y += height;
  }
  [super setFrameSize:NSMakeSize(width, y)];
}
@end

@implementation WRDConversationPanel {
  BOOL _host;
  NSWindow* _window;
  WRDTranscript* _history;
  NSMutableDictionary<NSNumber*, WRDChatRow*>* _rows;
  NSTextView* _entry;
  NSButton* _send;
  NSButton* _file;
  remote_desktop::Conversation::View _view;
  uint64_t _seen;
  base::RepeatingClosure _sendFile;
}

@synthesize viewerWindow = _viewerWindow;

- (instancetype)initWithSendFile:(base::RepeatingClosure)sendFile {
  if ((self = [super init])) {
    _sendFile = std::move(sendFile);
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 460, 480)
                                          styleMask:NSWindowStyleMaskTitled |
                                                    NSWindowStyleMaskClosable |
                                                    NSWindowStyleMaskMiniaturizable |
                                                    NSWindowStyleMaskResizable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary;
    _window.title = @(remote_desktop::l10n::Tr(Id::kChat));
    _window.contentMinSize = NSMakeSize(420, 220);
    NSScrollView* scroll =
        [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 90, 460, 390)];
    scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    scroll.hasVerticalScroller = YES;
    _rows = [[NSMutableDictionary alloc] init];
    _history = [[WRDTranscript alloc] initWithFrame:scroll.contentView.bounds];
    _history.autoresizingMask = NSViewWidthSizable;
    _history.accessibilityLabel = @(remote_desktop::l10n::Tr(Id::kChatHistory));
    scroll.documentView = _history;
    [_window.contentView addSubview:scroll];
    NSScrollView* input =
        [[NSScrollView alloc] initWithFrame:NSMakeRect(10, 47, 440, 35)];
    input.autoresizingMask = NSViewWidthSizable;
    input.hasVerticalScroller = YES;
    input.borderType = NSBezelBorder;
    _entry = [[NSTextView alloc] initWithFrame:input.contentView.bounds];
    _entry.richText = NO;
    _entry.delegate = self;
    _entry.autoresizingMask = NSViewWidthSizable;
    _entry.accessibilityLabel = @(remote_desktop::l10n::Tr(Id::kEnterMessage));
    input.documentView = _entry;
    [_window.contentView addSubview:input];
    _send = [NSButton buttonWithTitle:@(remote_desktop::l10n::Tr(Id::kSend))
                               target:self
                               action:@selector(send:)];
    _send.frame = NSMakeRect(375, 10, 74, 30);
    _send.autoresizingMask = NSViewMinXMargin;
    [_window.contentView addSubview:_send];
    _file = [NSButton buttonWithTitle:@(remote_desktop::l10n::Tr(Id::kSendFile))
                               target:self
                               action:@selector(file:)];
    _file.frame = NSMakeRect(10, 10, 106, 30);
    [_window.contentView addSubview:_file];
    [_window center];
  }
  return self;
}

- (instancetype)initForHostWithSendFile:(base::RepeatingClosure)sendFile {
  if ((self = [self initWithSendFile:std::move(sendFile)])) {
    _host = YES;
  }
  return self;
}
- (void)windowDidBecomeKey:(NSNotification*)note {
  if (_host)
    remote_desktop::Conversation::Get().SetEditing(true);
}
- (void)windowDidResignKey:(NSNotification*)note {
  if (_host)
    remote_desktop::Conversation::Get().SetEditing(false);
}
- (void)windowWillClose:(NSNotification*)note {
  // Closing the separate chat window can leave an active app with no key
  // window. Keep the Viewer's existing first responder and never activate
  // the app or take focus from another window or a file picker.
  NSWindow* viewer = self.viewerWindow;
  if (!_host && _window.isKeyWindow && NSApp.isActive && !NSApp.modalWindow &&
      !viewer.attachedSheet && viewer.isVisible && !viewer.isMiniaturized) {
    [viewer makeKeyWindow];
  }
}
- (BOOL)allowAction {
  return !_host || remote_desktop::IsLocalMacAction(NSApp.currentEvent);
}
- (BOOL)textView:(NSTextView*)view doCommandBySelector:(SEL)command {
  if (command != @selector(insertNewline:) || view.hasMarkedText ||
      (NSApp.currentEvent.modifierFlags & NSEventModifierFlagShift))
    return NO;
  [self send:view];
  return YES;
}
- (void)send:(id)sender {
  if (![self allowAction])
    return;
  if (remote_desktop::Conversation::Get().Send(
          base::SysNSStringToUTF8(_entry.string)))
    _entry.string = @"";
}
- (void)file:(id)sender {
  if (![self allowAction])
    return;
  _sendFile.Run();
}
- (BOOL)hasActiveFile {
  return _view.file_id != 0;
}
- (NSUInteger)unread {
  return _view.notices - _seen;
}
- (void)refreshCanSendFile:(BOOL)canSend {
  remote_desktop::Conversation::View next;
  if (remote_desktop::Conversation::Get().Read(_view.revision, &next, _view.language)) {
    if (_view.language != next.language) {
      _window.title = @(remote_desktop::l10n::Tr(Id::kChat));
      _file.title = @(remote_desktop::l10n::Tr(Id::kSendFile));
      _send.title = @(remote_desktop::l10n::Tr(Id::kSend));
      _history.accessibilityLabel =
          @(remote_desktop::l10n::Tr(Id::kChatHistory));
      _entry.accessibilityLabel =
          @(remote_desktop::l10n::Tr(Id::kEnterMessage));
    }
    const BOOL reveal = next.reveals > _view.reveals &&
                        (!_window.isVisible || _window.isMiniaturized);
    const BOOL follow = reveal ||
        NSMaxY(_history.visibleRect) >= NSHeight(_history.bounds) - 2;
    remote_desktop::SyncConversationRows(
        _view, next,
        [&](uint64_t key) {
          [_rows[@(key)] removeFromSuperview];
          [_rows removeObjectForKey:@(key)];
        },
        [&](const auto& entry, bool added, bool day, bool accept, bool cancel) {
          NSNumber* key = @(entry.sequence);
          if (added) {
            _rows[key] = [[WRDChatRow alloc] initWithEntry:entry host:_host];
            [_history addSubview:_rows[key]];
          }
          NSString* date =
              day ? base::SysUTF8ToNSString(next.DateLabel(entry)) : @"";
          [_rows[key] update:entry date:date accept:accept cancel:cancel];
        });
    _view = std::move(next);
    [_history arrange];
    if (reveal) {
      if (_window.isMiniaturized)
        [_window deminiaturize:nil];
      [_window orderFrontRegardless];
    }
    if (follow)
      [_history scrollPoint:NSMakePoint(0, NSHeight(_history.bounds))];
  }
  if (_entry.isEditable != _view.online)
    _entry.editable = _view.online;
  _send.enabled = _view.online;
  _file.enabled = canSend && !_view.file_id;
  if (_window.isKeyWindow)
    _seen = _view.notices;
}
- (void)show {
  [_window makeKeyAndOrderFront:nil];
  [_window makeFirstResponder:_entry];
}
- (void)close {
  [_window close];
}
@end
