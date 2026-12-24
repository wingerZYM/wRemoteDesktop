#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#include "base/apple/scoped_cftyperef.h"
#include "base/compiler_specific.h"
#import "remote_desktop/viewer/mac/metal_paint.h"
#import "remote_desktop/viewer/mac/viewer_canvas.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/webrtc/modules/desktop_capture/desktop_frame.h"

// Keep the test window off screen and give its canvas a deterministic backing
// scale and visibility even in an SSH session with no attached display.
@interface WRDPaintTestWindow : NSWindow
@end
@implementation WRDPaintTestWindow
- (CGFloat)backingScaleFactor {
  return 2;
}
- (NSWindowOcclusionState)occlusionState {
  return NSWindowOcclusionStateVisible;
}
@end

namespace {
constexpr int kCanvas = 64;
constexpr uint32_t kGreen = 0x0000ff00;

void CheckMetalPixels() {
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  auto* scaler = [[WRDMetalScaler alloc] initWithDevice:device];
  auto desc = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                   width:8
                                  height:8
                               mipmapped:NO];
  desc.storageMode = MTLStorageModePrivate;
  desc.usage = MTLTextureUsageRenderTarget;
  id<MTLTexture> target = [device newTextureWithDescriptor:desc];
  constexpr size_t kPitch = 256;
  id<MTLBuffer> result =
      [device newBufferWithLength:8 * kPitch
                          options:MTLResourceStorageModeShared];
  EXPECT_TRUE(scaler && target && result);
  std::array<uint32_t, 20> source{};
  for (int y = 0; y < 4; ++y) {
    source[y * 5 + 1] = source[y * 5 + 3] = y < 2 ? 0xff0000 : 0x0000ff;
    source[y * 5 + 4] = kGreen;  // Row padding.
  }
  auto draw = [&](int extent) {
    MTLViewport viewport{1, 1, double(extent), double(extent), 0, 1};
    auto command =
        [scaler encodePixels:reinterpret_cast<const uint8_t*>(source.data())
                       width:4
                      height:4
                      stride:5 * sizeof(uint32_t)
                      target:target
                    viewport:viewport];
    EXPECT_TRUE(command);
    auto blit = [command blitCommandEncoder];
    [blit copyFromTexture:target
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(8, 8, 1)
                        toBuffer:result
               destinationOffset:0
          destinationBytesPerRow:kPitch
        destinationBytesPerImage:kPitch * 8];
    [blit endEncoding];
    [command commit];
    [command waitUntilCompleted];
    EXPECT_TRUE(command.status == MTLCommandBufferStatusCompleted);
    std::array<uint32_t, 8 * kPitch / sizeof(uint32_t)> pixels;
    EXPECT_TRUE(result.length == sizeof(pixels));
    // SAFETY: the completed blit filled the shared buffer, allocated above
    // with exactly the same byte length as the destination array.
    UNSAFE_BUFFERS(std::memcpy(pixels.data(), result.contents, sizeof(pixels)));
    return pixels;
  };
  constexpr size_t kRow = kPitch / sizeof(uint32_t);
  const auto native = draw(4);
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      EXPECT_TRUE(native[(1 + y) * kRow + 1 + x] ==
                  (0xff000000 | source[y * 5 + x]));
    }
  }
  const auto enlarged = draw(6);
  const auto edge = enlarged[kRow + 2];
  EXPECT_TRUE((edge & 0xff00ffff) == 0xff000000);
  EXPECT_TRUE(std::abs(int((edge >> 16) & 255) - 143) <= 1);
  EXPECT_TRUE(enlarged[0] == 0xff000000 &&
              enlarged[7 * kRow + 7] == 0xff000000);
}

void Feed(WRDCanvas* canvas, int width, int height) {
  auto frame = std::make_unique<webrtc::BasicDesktopFrame>(
      webrtc::DesktopSize(width, height));
  std::vector<uint32_t> pixels(width * height, kGreen);
  frame->CopyPixelsFrom(reinterpret_cast<const uint8_t*>(pixels.data()),
                        width * 4, webrtc::DesktopRect::MakeWH(width, height));
  [canvas setDecodedFrame:std::move(frame)];
  [canvas updateControls];
}

CAMetalLayer* PresentationLayer(WRDCanvas* canvas) {
  for (CALayer* layer in canvas.layer.sublayers) {
    if ([layer isKindOfClass:CAMetalLayer.class]) {
      return static_cast<CAMetalLayer*>(layer);
    }
  }
  return nil;
}

std::vector<uint32_t> AppKitSnapshot(WRDCanvas* canvas) {
  const int side = kCanvas * canvas.window.backingScaleFactor;
  std::vector<uint32_t> pixels(side * side);
  base::apple::ScopedCFTypeRef<CGColorSpaceRef> rgb(
      CGColorSpaceCreateDeviceRGB());
  base::apple::ScopedCFTypeRef<CGContextRef> target(CGBitmapContextCreate(
      pixels.data(), side, side, 8, side * 4, rgb.get(),
      kCGBitmapByteOrder32Little |
          static_cast<unsigned>(kCGImageAlphaNoneSkipFirst)));
  EXPECT_TRUE(target);
  CGContextScaleCTM(target.get(), canvas.window.backingScaleFactor,
                    canvas.window.backingScaleFactor);
  [NSGraphicsContext saveGraphicsState];
  NSGraphicsContext.currentContext =
      [NSGraphicsContext graphicsContextWithCGContext:target.get() flipped:NO];
  [canvas drawRect:canvas.bounds];
  CGContextFlush(target.get());
  [NSGraphicsContext restoreGraphicsState];
  return pixels;
}

bool AppKitDrawsGreen(WRDCanvas* canvas) {
  return std::ranges::any_of(AppKitSnapshot(canvas), [](uint32_t px) {
    return (px & 0xffffff) == kGreen;
  });
}
}  // namespace

TEST(MacPaintTest, MetalAndAppKit) {
  @autoreleasepool {
    [NSApplication sharedApplication];
    CheckMetalPixels();
    auto* window = [[WRDPaintTestWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, kCanvas, kCanvas)
                  styleMask:NSWindowStyleMaskBorderless
                    backing:NSBackingStoreBuffered
                      defer:YES];
    auto* canvas = [[WRDCanvas alloc] initWithFrame:window.contentView.bounds];
    canvas.wantsLayer = YES;
    [window.contentView addSubview:canvas];
    Feed(canvas, 32, 16);  // 4x enlargement on the 2x backing store.
    auto* layer = PresentationLayer(canvas);
    EXPECT_TRUE(layer && !layer.hidden);
    EXPECT_TRUE(CGSizeEqualToSize(layer.drawableSize, CGSizeMake(128, 128)));
    Feed(canvas, 128, 128);  // 1:1 in physical pixels.
    EXPECT_TRUE(PresentationLayer(canvas) == layer && !layer.hidden);
    Feed(canvas, 512, 512);  // Reduction with a mip level.
    EXPECT_TRUE(PresentationLayer(canvas) == layer && !layer.hidden);
    // A valid desktop wider than the Metal texture limit forces AppKit back
    // onto the same latest frame, even if the prior GPU submission is pending.
    Feed(canvas, 16385, 64);
    NSDate* limit = [NSDate dateWithTimeIntervalSinceNow:3];
    while (PresentationLayer(canvas) && limit.timeIntervalSinceNow > 0) {
      [NSThread sleepForTimeInterval:0.005];
      [canvas updateControls];
    }
    EXPECT_TRUE(!PresentationLayer(canvas) && AppKitDrawsGreen(canvas));
    Feed(canvas, 32, 16);
    const auto enlarged = AppKitSnapshot(canvas);
    EXPECT_TRUE((enlarged[64 * 128 + 8] & 0xffffff) == kGreen);
    EXPECT_TRUE((enlarged[64 * 128 + 120] & 0xffffff) == kGreen);
    EXPECT_TRUE((enlarged[8 * 128 + 64] & 0xffffff) == 0);
    EXPECT_TRUE((enlarged[120 * 128 + 64] & 0xffffff) == 0);
    Feed(canvas, 512, 512);
    EXPECT_TRUE(!PresentationLayer(canvas) && AppKitDrawsGreen(canvas));
    [canvas resetDisplay];
    EXPECT_TRUE(!AppKitDrawsGreen(canvas));
  }
}
