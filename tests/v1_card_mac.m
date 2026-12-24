// Synthetic 4K source for the cross-machine H.264 preflight.
// Build with clang -fobjc-arc -framework Cocoa. Pipe stdout to the collector.
#import <Cocoa/Cocoa.h>
#include <time.h>
#include <unistd.h>

@interface PreflightCard : NSView
@property(nonatomic) NSUInteger number;
@end

@implementation PreflightCard {
  NSImage* _tiles[16];
}
- (BOOL)isFlipped {
  return YES;
}

- (instancetype)initWithFrame:(NSRect)frame {
  self = [super initWithFrame:frame];
  if (self) {
    uint32_t seed = 159239;
    for (int i = 0; i < 16; i++) {
      NSBitmapImageRep* tile = [[NSBitmapImageRep alloc]
          initWithBitmapDataPlanes:NULL
                        pixelsWide:320
                        pixelsHigh:18
                     bitsPerSample:8
                   samplesPerPixel:3
                          hasAlpha:NO
                          isPlanar:NO
                    colorSpaceName:NSDeviceRGBColorSpace
                       bytesPerRow:960
                      bitsPerPixel:24];
      for (int j = 0; j < 960 * 18; j++) {
        seed = seed * 1664525u + 1013904223u;
        tile.bitmapData[j] = seed >> 24;
      }
      _tiles[i] = [[NSImage alloc] initWithSize:NSMakeSize(320, 18)];
      [_tiles[i] addRepresentation:tile];
    }
  }
  return self;
}

- (void)drawRect:(NSRect)dirty {
  unsigned n = (unsigned)++_number;
  uint64_t when = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000;
  [[NSColor colorWithWhite:0.12 alpha:1] setFill];
  NSRectFill(self.bounds);
  NSGraphicsContext.currentContext.imageInterpolation =
      NSImageInterpolationNone;
  [_tiles[n % 16] drawInRect:NSMakeRect(0, 0, 3840, 216)];
  NSDictionary* attributes = @{
    NSFontAttributeName :
        [NSFont monospacedSystemFontOfSize:46 weight:NSFontWeightMedium],
    NSForegroundColorAttributeName : [NSColor whiteColor]
  };
  [@"wRemoteDesktop   /   159   /   H.264     3840 × 2160"
         drawAtPoint:NSMakePoint(456, 540)
      withAttributes:attributes];
  [@"20     7.2     3     10     20    Mbit/s"
         drawAtPoint:NSMakePoint(456, 1570)
      withAttributes:attributes];
  unsigned parity = (n ^ (n >> 4) ^ (n >> 8) ^ (n >> 12)) & 15;
  unsigned bits = (10u << 20) | (n << 4) | parity;
  for (int row = 0; row < 2; row++) {
    for (int i = 0; i < 24; i++) {
      BOOL white = ((bits >> (23 - i)) & 1) ^ row;
      [(white ? NSColor.whiteColor : NSColor.blackColor) setFill];
      NSRectFill(NSMakeRect(480 + 120 * i, 900 + 180 * row, 120, 180));
    }
  }
  printf("%u %llu\n", n, (unsigned long long)when);
  fflush(stdout);
}
@end

int main(int argc, char** argv) {
  @autoreleasepool {
    if (argc != 2 || strcmp(argv[1], "--synthetic-4k") != 0) {
      return 2;
    }
    NSApplication* app = NSApplication.sharedApplication;
    [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSScreen* screen = NSScreen.screens.firstObject;
    NSRect bounds = screen.frame;
    if (NSScreen.screens.count != 1 || screen.backingScaleFactor != 1 ||
        bounds.size.width != 3840 || bounds.size.height != 2160) {
      return 3;
    }
    NSWindow* window =
        [[NSWindow alloc] initWithContentRect:bounds
                                    styleMask:NSWindowStyleMaskBorderless
                                      backing:NSBackingStoreBuffered
                                        defer:NO];
    PreflightCard* card = [[PreflightCard alloc] initWithFrame:bounds];
    window.contentView = card;
    window.opaque = YES;
    window.hasShadow = NO;
    window.level = NSFloatingWindowLevel;
    window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces;
    [window orderFrontRegardless];
    pid_t parent = getppid();
    NSTimeInterval until = NSProcessInfo.processInfo.systemUptime + 420;
    [NSTimer
        scheduledTimerWithTimeInterval:0.04
                               repeats:YES
                                 block:^(NSTimer* timer) {
                                   if (parent != getppid() ||
                                       card.number >= 65535 ||
                                       NSProcessInfo.processInfo.systemUptime >
                                           until ||
                                       !NSEqualRects(
                                           NSScreen.screens.firstObject.frame,
                                           bounds) ||
                                       NSScreen.screens.count != 1 ||
                                       !window.visible) {
                                     [app terminate:nil];
                                     return;
                                   }
                                   card.needsDisplay = YES;
                                 }];
    [app run];
  }
  return 0;
}
