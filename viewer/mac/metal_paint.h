#pragma once

#import <Metal/Metal.h>

// Encodes one BGRA frame into an opaque BGRA8 target. The caller commits the
// command and completes it before reusing the scaler's upload texture.
@interface WRDMetalScaler : NSObject
- (instancetype)initWithDevice:(id<MTLDevice>)device;
- (id<MTLCommandBuffer>)encodePixels:(const uint8_t*)pixels
                               width:(NSUInteger)width
                              height:(NSUInteger)height
                              stride:(NSUInteger)stride
                              target:(id<MTLTexture>)target
                            viewport:(MTLViewport)viewport;
@end
