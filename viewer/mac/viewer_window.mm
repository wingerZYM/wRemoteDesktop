#include "remote_desktop/shared/diagnostics.h"
#include "remote_desktop/viewer/viewer_window.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

#include "base/apple/scoped_cftyperef.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "remote_desktop/shared/conversation.h"
#import "remote_desktop/shared/mac/conversation_panel.h"
#include "remote_desktop/shared/runtime.h"
#import "remote_desktop/viewer/mac/image_paint.h"
#import "remote_desktop/viewer/mac/metal_paint.h"
#import "remote_desktop/viewer/mac/viewer_canvas.h"
#include "remote_desktop/viewer/viewport.h"
#include "remoting/proto/event.pb.h"
#include "remoting/protocol/input_stub.h"
#include "third_party/webrtc/modules/desktop_capture/shared_desktop_frame.h"
#include "ui/events/cocoa/cocoa_event_utils.h"
#include "ui/events/keycodes/dom/keycode_converter.h"
#include "viewer_client.h"

using remote_desktop::VideoRect;
using remoting::protocol::MouseEvent;

#include "remote_desktop/app/l10n/language.h"
#include "remote_desktop/app/settings/editor.h"
#import "remote_desktop/app/l10n/mac_language.h"

namespace loc = remote_desktop::l10n;
using loc::Id;
using loc::Tr;

namespace {
constexpr CGFloat kToolbarHeight = 32;
}  // namespace

namespace remote_desktop {
namespace {
base::apple::ScopedCFTypeRef<CGImageRef> FrameImage(
    std::unique_ptr<webrtc::DesktopFrame> frame);
}
}  // namespace remote_desktop

@implementation WRDCanvas {
  raw_ptr<remoting::RemotingClient> _client;
  base::RepeatingClosure _quit;
  std::set<uint32_t> _keys;
  std::set<MouseEvent::MouseButton> _buttons;
  std::unique_ptr<webrtc::SharedDesktopFrame> _frame;
  uint64_t _frameSerial, _submittedSerial;
  NSImage* _image;
  CAMetalLayer* _metalLayer;
  WRDMetalScaler* _scaler;
  id<MTLCommandBuffer> _inFlight;
  bool _videoDirty;
  bool _metalFailed;
  bool _displayed;
  BOOL _paused;
  loc::Language _language;
  unsigned _revision;
  NSPopUpButton* _screens;
  NSButton* _chat;
  NSTextField* _resolution;
  NSButton* _disconnect;
  WRDConversationPanel* _panel;
}

- (BOOL)isFlipped {
  return YES;
}
- (BOOL)acceptsFirstResponder {
  return YES;
}
- (void)attach:(remoting::RemotingClient*)client
          quit:(base::RepeatingClosure)quit {
  _client = client;
  _quit = std::move(quit);
  _panel = [[WRDConversationPanel alloc]
      initWithSendFile:base::BindRepeating(
                           [](remoting::RemotingClient* peer) {
                             peer->SendFile();
                           },
                           base::Unretained(client))];
  _panel.viewerWindow = self.window;
  _client->SetFileDialogs(
      base::BindRepeating(&remote_desktop::MakeMacUploadDialog));
}
- (void)createControls:(NSView*)bar {
  _screens = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(8, 2, 170, 27)
                                        pullsDown:NO];
  _screens.target = self;
  _screens.action = @selector(selectDisplay:);
  [bar addSubview:_screens];
  _chat = [NSButton buttonWithTitle:@(Tr(Id::kChat))
                             target:self
                             action:@selector(showChat:)];
  _resolution = [NSTextField labelWithString:@""];
  _resolution.textColor = NSColor.secondaryLabelColor;
  [bar addSubview:_resolution];
  _disconnect = [NSButton buttonWithTitle:@(Tr(Id::kDisconnect))
                                  target:self action:@selector(disconnect:)];
  [self layoutToolbar];
  [bar addSubview:_disconnect];
  [bar addSubview:_chat];
  __weak __typeof__(self) weakSelf = self;
  loc::WatchMacLanguage(bar, ^{ [weakSelf updateControls]; });
  [self updateControls];
}
- (void)layoutToolbar {
  if (!_disconnect)
    return;
  const CGFloat right = NSWidth(self.bounds) - 6;
  _disconnect.frame = NSMakeRect(right - 96, 2, 96, 27);
  _chat.frame = NSMakeRect(right - 222, 2, 122, 27);
  CGFloat available = NSMinX(_chat.frame) - 14;
  _screens.frame = NSMakeRect(8, 2, MIN(available, 170), 27);
  _resolution.frame = NSMakeRect(NSMaxX(_screens.frame) + 4, 5, 102, 20);
  _resolution.hidden = NSMaxX(_resolution.frame) + 4 > NSMinX(_chat.frame);
}
- (void)updateControls {
  [self updateVideo];
  if (!_client)
    return;
  loc::RefreshLanguage();
  if (_language != loc::EffectiveLanguage()) loc::InstallMacAppMenu(true);
  const bool paused = remote_desktop::ChatChannel::ViewerPaused();
  if (_paused != paused || _language != loc::EffectiveLanguage() || _revision != _client->displays().revision()) {
    _language = loc::EffectiveLanguage();
    _paused = paused;
    self.window.title = @(loc::WindowTitle(
        paused ? Id::kDesktopPaused : Id::kDesktopTitle).c_str());
    _disconnect.title = @(Tr(Id::kDisconnect));
    _revision = _client->displays().revision();
    [_screens removeAllItems];
    NSUInteger number = 0;
    for (const auto& screen : _client->displays().items()) {
      [_screens
          addItemWithTitle:@(loc::DisplayLabel(++number, screen.primary).c_str())];
      _screens.lastItem.representedObject = @(screen.id);
      if (_client->displays().selected() == screen.id)
        [_screens selectItem:_screens.lastItem];
    }
  }
  _screens.enabled = _screens.numberOfItems > 0;
  [_panel refreshCanSendFile:_client->CanSendFile()];
  _chat.enabled = remote_desktop::Conversation::Get().online() ||
                  _client->upload_available();
  _chat.title =
      _panel.unread
          ? [NSString
                stringWithFormat:@"%@ (%lu)", @(Tr(Id::kChat)),
                                 static_cast<unsigned long>(_panel.unread)]
          : @(Tr(Id::kChat));
}
- (void)selectDisplay:(id)sender {
  if (_client && _screens.selectedItem)
    _client->SelectScreen(
        [_screens.selectedItem.representedObject longLongValue]);
}
- (void)disconnect:(id)sender {
  [self releaseInputs];
  remote_desktop::Status("LOCAL_DISCONNECT");
  [self.window performClose:sender];
}
- (void)showChat:(id)sender {
  [self releaseInputs];
  [_panel show];
}
- (VideoRect)videoRect {
  if (!_frame) {
    return {};
  }
  return remote_desktop::FitVideo(
      self.bounds.size.width, self.bounds.size.height, _frame->size().width(),
      _frame->size().height(), self.window.backingScaleFactor);
}
- (void)setDecodedFrame:(std::unique_ptr<webrtc::DesktopFrame>)frame {
  if (!_frame || !_frame->size().equals(frame->size())) {
    _resolution.stringValue = [NSString stringWithFormat:@"%d × %d",
        frame->size().width(), frame->size().height()];
  }
  ++_frameSerial;
  remote_desktop::diagnostics::ReceivedFrame(
      frame->size().width(), frame->size().height(), _frameSerial);
  _frame = webrtc::SharedDesktopFrame::Wrap(std::move(frame));
  _image = nil;
  _videoDirty = true;
}
- (void)setFrameSize:(NSSize)size {
  [super setFrameSize:size];
  [self layoutToolbar];
  _videoDirty = true;
}
- (void)disableMetal {
  [_metalLayer removeFromSuperlayer];
  _metalLayer = nil;
  _scaler = nil;
  _inFlight = nil;
  _metalFailed = true;
  _videoDirty = true;
}
- (BOOL)submitMetal:(MTLViewport)viewport scale:(CGFloat)scale {
  if (!_scaler) {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    _scaler = [[WRDMetalScaler alloc] initWithDevice:device];
    if (!_scaler) {
      return NO;
    }
    _metalLayer = [CAMetalLayer layer];
    _metalLayer.device = device;
    _metalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    _metalLayer.opaque = YES;
    _metalLayer.actions = @{@"hidden" : NSNull.null};
    _metalLayer.hidden = YES;
    [self.layer addSublayer:_metalLayer];
  }
  const CGSize canvas = CGSizeMake(std::floor(self.bounds.size.width * scale),
                                   std::floor(self.bounds.size.height * scale));
  if (canvas.width > 16384 || canvas.height > 16384) {
    return NO;
  }
  if (!CGRectEqualToRect(_metalLayer.frame, self.bounds) ||
      _metalLayer.contentsScale != scale ||
      !CGSizeEqualToSize(_metalLayer.drawableSize, canvas)) {
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _metalLayer.frame = self.bounds;
    _metalLayer.contentsScale = scale;
    _metalLayer.drawableSize = canvas;
    [CATransaction commit];
  }
  id<CAMetalDrawable> drawable = [_metalLayer nextDrawable];
  if (!drawable) {
    return NO;
  }
  _inFlight = [_scaler encodePixels:_frame->data()
                              width:_frame->size().width()
                             height:_frame->size().height()
                             stride:_frame->stride()
                             target:drawable.texture
                           viewport:viewport];
  if (!_inFlight) {
    return NO;
  }
  [_inFlight presentDrawable:drawable];
  _submittedSerial = _frameSerial;
  [_inFlight commit];
  _metalLayer.hidden = NO;
  _displayed = true;
  return YES;
}
- (void)updateVideo {
  if (_inFlight.status == MTLCommandBufferStatusError) {
    NSLog(@"Metal draw failed: %@", _inFlight.error);
    [self disableMetal];
  } else if (_inFlight && _inFlight.status == MTLCommandBufferStatusCompleted) {
    remote_desktop::diagnostics::PaintedFrame("Metal", _submittedSerial);
    _inFlight = nil;
  }
  if (!_videoDirty || !_frame || !self.window) {
    return;
  }
  const auto rect = [self videoRect];
  const CGFloat scale = self.window.backingScaleFactor;
  const MTLViewport viewport = {std::round(rect.x * scale),
                                std::round(rect.y * scale),
                                std::round(rect.width * scale),
                                std::round(rect.height * scale),
                                0,
                                1};
  if (!_metalFailed && viewport.width > 0 && viewport.height > 0) {
    // Keep the latest decoded frame while the upload texture is in use.
    if (_inFlight ||
        !(self.window.occlusionState & NSWindowOcclusionStateVisible)) {
      return;
    }
    if ([self submitMetal:viewport scale:scale]) {
      _videoDirty = false;
      return;
    }
    NSLog(@"Metal frame unavailable. Switching to AppKit.");
    [self disableMetal];
  }
  _metalLayer.hidden = YES;
  _videoDirty = false;
  self.needsDisplay = YES;
}
- (void)drawRect:(NSRect)dirty {
  [NSColor.blackColor setFill];
  NSRectFill(dirty);
  if (!_frame || (_metalLayer && !_metalLayer.hidden)) {
    return;
  }
  if (!_image) {
    if (auto cg = remote_desktop::FrameImage(_frame->Share())) {
      _image =
          [[NSImage alloc] initWithCGImage:cg.get()
                                      size:NSMakeSize(_frame->size().width(),
                                                      _frame->size().height())];
    }
  }
  if (_image) {
    const auto rect = [self videoRect];
    remote_desktop::DrawViewerImage(
        _image, NSMakeRect(rect.x, rect.y, rect.width, rect.height),
        self.window.backingScaleFactor);
    remote_desktop::diagnostics::PaintedFrame("AppKit", _frameSerial);
    _displayed = true;
  }
}

- (void)keyEvent:(NSEvent*)event {
  if (!_client || !_displayed || !_client->input() ||
      !self.window.isKeyWindow || self.window.firstResponder != self)
    return;
  const auto code = ui::KeycodeConverter::NativeKeycodeToDomCode(event.keyCode);
  const uint32_t usb = ui::KeycodeConverter::DomCodeToUsbKeycode(code);
  if (!usb)
    return;
  bool down = !ui::IsKeyUpEvent(event);
  if (down)
    _keys.insert(usb);
  else if (!_keys.erase(usb))
    return;
  remoting::protocol::KeyEvent key;
  key.set_usb_keycode(usb);
  key.set_pressed(down);
  _client->input()->InjectKeyEvent(key);
}
- (void)keyDown:(NSEvent*)event {
  [self keyEvent:event];
}
- (void)keyUp:(NSEvent*)event {
  [self keyEvent:event];
}
- (void)flagsChanged:(NSEvent*)event {
  [self keyEvent:event];
}

- (void)pointer:(NSEvent*)event {
  if (!self.window.isKeyWindow || self.window.attachedSheet || !_client ||
      !_client->input() || !_displayed || !_client->displays().selected())
    return;
  const auto type = event.type;
  bool down = type == NSEventTypeLeftMouseDown ||
              type == NSEventTypeRightMouseDown ||
              type == NSEventTypeOtherMouseDown;
  bool up = type == NSEventTypeLeftMouseUp || type == NSEventTypeRightMouseUp ||
            type == NSEventTypeOtherMouseUp;
  NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
  const auto rect = [self videoRect];
  if (!rect.width || !rect.height)
    return;
  if (!NSPointInRect(p, NSMakeRect(rect.x, rect.y, rect.width, rect.height)) &&
      (down || _buttons.empty()))
    return;
  MouseEvent mouse;
  if (down || up) {
    MouseEvent::MouseButton button;
    switch (event.buttonNumber) {
      case 0:
        button = MouseEvent::BUTTON_LEFT;
        break;
      case 1:
        button = MouseEvent::BUTTON_RIGHT;
        break;
      case 2:
        button = MouseEvent::BUTTON_MIDDLE;
        break;
      case 3:
        button = MouseEvent::BUTTON_BACK;
        break;
      case 4:
        button = MouseEvent::BUTTON_FORWARD;
        break;
      default:
        return;
    }
    if (down) {
      [self.window makeFirstResponder:self];
      _buttons.insert(button);
    } else if (!_buttons.erase(button)) {
      return;
    }
    mouse.set_button(button);
    mouse.set_button_down(down);
  } else if (type == NSEventTypeScrollWheel) {
    const double scale = event.hasPreciseScrollingDeltas
                             ? 1.0 / ui::kScrollbarPixelsPerCocoaTick
                             : 1;
    mouse.set_wheel_delta_x(event.scrollingDeltaX * scale * 120);
    mouse.set_wheel_delta_y(event.scrollingDeltaY * scale * 120);
    mouse.set_wheel_ticks_x(event.scrollingDeltaX * scale);
    mouse.set_wheel_ticks_y(event.scrollingDeltaY * scale);
  }
  auto* pos = mouse.mutable_fractional_coordinate();
  pos->set_screen_id(*_client->displays().selected());
  pos->set_x(remote_desktop::FractionalPosition(p.x, rect.x, rect.width, self.window.backingScaleFactor));
  pos->set_y(remote_desktop::FractionalPosition(p.y, rect.y, rect.height, self.window.backingScaleFactor));
  _client->input()->InjectMouseEvent(mouse);
}
- (void)mouseDown:(NSEvent*)e {
  [self pointer:e];
}
- (void)mouseUp:(NSEvent*)e {
  [self pointer:e];
}
- (void)mouseMoved:(NSEvent*)e {
  [self pointer:e];
}
- (void)mouseDragged:(NSEvent*)e {
  [self pointer:e];
}
- (void)rightMouseDown:(NSEvent*)e {
  [self pointer:e];
}
- (void)rightMouseUp:(NSEvent*)e {
  [self pointer:e];
}
- (void)rightMouseDragged:(NSEvent*)e {
  [self pointer:e];
}
- (void)otherMouseDown:(NSEvent*)e {
  [self pointer:e];
}
- (void)otherMouseUp:(NSEvent*)e {
  [self pointer:e];
}
- (void)otherMouseDragged:(NSEvent*)e {
  [self pointer:e];
}
- (void)scrollWheel:(NSEvent*)e {
  [self pointer:e];
}
- (void)releaseInputs {
  if (_client && _client->input()) {
    for (auto usb : _keys) {
      remoting::protocol::KeyEvent key;
      key.set_usb_keycode(usb);
      key.set_pressed(false);
      _client->input()->InjectKeyEvent(key);
    }
    for (auto button : _buttons) {
      MouseEvent mouse;
      mouse.set_button(button);
      mouse.set_button_down(false);
      _client->input()->InjectMouseEvent(mouse);
    }
  }
  _keys.clear();
  _buttons.clear();
}
- (BOOL)resignFirstResponder {
  [self releaseInputs];
  return [super resignFirstResponder];
}
- (void)windowDidChangeBackingProperties:(NSNotification*)note {
  _videoDirty = true;
}
- (void)windowDidResignKey:(NSNotification*)note {
  [self releaseInputs];
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
  if (_quit)
    _quit.Run();
  return NSTerminateCancel;
}
- (void)windowWillClose:(NSNotification*)note {
  if (_quit)
    _quit.Run();
}
- (void)resetDisplay {
  [self releaseInputs];
  _frame.reset();
  _resolution.stringValue = @"";
  _image = nil;
  _metalLayer.hidden = YES;
  _videoDirty = false;
  _displayed = false;
  self.needsDisplay = YES;
}
- (void)detach {
  [self resetDisplay];
  _client = nullptr;
  _quit.Reset();
  _panel.viewerWindow = nil;
  [_panel close];
  _panel = nil;
}
@end

namespace remote_desktop {
namespace {
// CoreGraphics can retain the decoder buffer beyond drawRect or a resize.
base::apple::ScopedCFTypeRef<CGImageRef> FrameImage(
    std::unique_ptr<webrtc::DesktopFrame> frame) {
  using base::apple::ScopedCFTypeRef;
  if (!frame || frame->size().is_empty() || !frame->data())
    return ScopedCFTypeRef<CGImageRef>();
  const auto size = frame->size();
  const int stride = frame->stride();
  if (stride <= 0 || size.width() > stride / 4)
    return ScopedCFTypeRef<CGImageRef>();
  const size_t bytes =
      static_cast<size_t>(stride) * (size.height() - 1) + size.width() * 4;
  ScopedCFTypeRef<CGDataProviderRef> provider(CGDataProviderCreateWithData(
      frame.get(), frame->data(), bytes, [](void* owner, const void*, size_t) {
        delete static_cast<webrtc::DesktopFrame*>(owner);
      }));
  if (!provider)
    return ScopedCFTypeRef<CGImageRef>();
  frame.release();
  ScopedCFTypeRef<CGColorSpaceRef> rgb(CGColorSpaceCreateDeviceRGB());
  return ScopedCFTypeRef<CGImageRef>(
      CGImageCreate(size.width(), size.height(), 8, 32, stride, rgb.get(),
                    static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Little) |
                        kCGImageAlphaNoneSkipFirst,
                    provider.get(), nullptr, true, kCGRenderingIntentDefault));
}

class Window final : public ViewerWindow {
 public:
  Window(base::RepeatingClosure quit, bool first_frame)
      : quit_(std::move(quit)), first_frame_(first_frame) {}
  ~Window() override { Detach(); }

  bool Open(remoting::RemotingClient* client) override {
    if (first_frame_)
      return true;
    prefs::SetActions([client] { return prefs::Screens(client); });
    NSApplication* app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyRegular];
    [app finishLaunching];
    window_ = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 960, 570)
                                          styleMask:NSWindowStyleMaskTitled |
                                                    NSWindowStyleMaskResizable |
                                                    NSWindowStyleMaskClosable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    window_.releasedWhenClosed = NO;
    window_.contentMinSize = NSMakeSize(340, 160);
    window_.title = @(loc::WindowTitle(Id::kDesktopTitle).c_str());
    canvas_ = [[WRDCanvas alloc] initWithFrame:NSMakeRect(0, 0, 960, 570 - kToolbarHeight)];
    canvas_.wantsLayer = YES;
    canvas_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [window_.contentView addSubview:canvas_];
    [canvas_ attach:client quit:quit_];
    NSView* bar = [[NSView alloc] initWithFrame:NSMakeRect(0, 570 - kToolbarHeight, 960, kToolbarHeight)];
    bar.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [window_.contentView addSubview:bar];
    [canvas_ createControls:bar];
    window_.delegate = canvas_;
    app.delegate = canvas_;
    window_.acceptsMouseMovedEvents = YES;
    [window_ center];
    return true;
  }
  void Pump() override {
    if (!window_)
      return;
    @autoreleasepool {
      [canvas_ updateControls];
      for (int i = 0; i < 64; ++i) {
        NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                            untilDate:NSDate.distantPast
                                               inMode:NSDefaultRunLoopMode
                                              dequeue:YES];
        if (!event)
          break;
        [NSApp sendEvent:event];
      }
      [NSApp updateWindows];
    }
  }
  void Detach() override {
    prefs::SetActions({});
    if (canvas_)
      NSApp.delegate = nil;
    [canvas_ detach];
    window_.delegate = nil;
    [window_ close];
    window_ = nil;
    canvas_ = nil;
  }
  void OnDisplayChanged() override { [canvas_ resetDisplay]; }
  bool saw_frame() const override { return saw_frame_; }
  void OnConnected() override { Status("CONNECTED"); }
  void OnConnectionFailed() override {
    Status("CONNECTION_FAILED");
    quit_.Run();
  }
  void OnDisconnected() override { quit_.Run(); }
  PixelFormat GetPixelFormat() override { return FORMAT_BGRA; }
  std::unique_ptr<webrtc::DesktopFrame> AllocateFrame(
      const webrtc::DesktopSize& size) override {
    return std::make_unique<webrtc::BasicDesktopFrame>(size);
  }
  void DrawFrame(std::unique_ptr<webrtc::DesktopFrame> frame,
                 base::OnceClosure done) override {
    if (frame && frame->data() && !frame->size().is_empty() &&
        frame->stride() / 4 >= frame->size().width()) {
      const auto size = frame->size();
      if (canvas_) {
        [canvas_ setDecodedFrame:std::move(frame)];
      }
      if (!saw_frame_) {
        saw_frame_ = true;
        if (window_) {
          SizeToFrame(size);
          [window_ makeKeyAndOrderFront:nil];
          [window_ makeFirstResponder:canvas_];
          if (@available(macOS 14.0, *)) {
            [NSApp activate];
          } else {
            [NSApp activateIgnoringOtherApps:YES];
          }
        }
        Status("FIRST_FRAME " + std::to_string(size.width()) + "x" +
               std::to_string(size.height()));
      }
    }
    std::move(done).Run();
    if (first_frame_ && saw_frame_) {
      quit_.Run();
    }
  }

 private:
  void SizeToFrame(webrtc::DesktopSize size) {
    NSScreen* screen = window_.screen ?: NSScreen.mainScreen;
    if (!screen)
      return;
    const NSRect work = screen.visibleFrame;
    const NSRect content = [window_ contentRectForFrameRect:work];
    const auto fit = FitVideo(content.size.width, content.size.height - kToolbarHeight,
                              size.width(), size.height(),
                              screen.backingScaleFactor);
    if (!fit.width || !fit.height)
      return;
    NSRect frame = [window_ frameRectForContentRect:NSMakeRect(
        0, 0, std::max<CGFloat>(fit.width, window_.contentMinSize.width),
        std::max<CGFloat>(fit.height + kToolbarHeight, window_.contentMinSize.height))];
    frame.origin = NSMakePoint(NSMidX(work) - frame.size.width / 2,
                               NSMidY(work) - frame.size.height / 2);
    [window_ setFrame:frame display:NO];
  }

  base::RepeatingClosure quit_;
  const bool first_frame_;
  bool saw_frame_ = false;
  NSWindow* __strong window_ = nil;
  WRDCanvas* __strong canvas_ = nil;
};
}  // namespace

std::unique_ptr<ViewerWindow> CreateViewerWindow(base::RepeatingClosure quit,
                                                 bool first_frame) {
  return std::make_unique<Window>(std::move(quit), first_frame);
}
}  // namespace remote_desktop
