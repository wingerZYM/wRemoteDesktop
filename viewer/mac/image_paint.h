#pragma once

#import <AppKit/AppKit.h>

namespace remote_desktop {

inline void DrawViewerImage(NSImage* image,
                            NSRect rect,
                            CGFloat backing_scale) {
  const bool downscale = NSWidth(rect) * backing_scale < image.size.width ||
                         NSHeight(rect) * backing_scale < image.size.height;
  NSDictionary* hints =
      downscale
          ? @{NSImageHintInterpolation : @(NSImageInterpolationHigh)}
          : nil;
  [image drawInRect:rect
            fromRect:NSZeroRect
           operation:NSCompositingOperationCopy
            fraction:1
      respectFlipped:YES
               hints:hints];
}

}  // namespace remote_desktop
