#import "remote_desktop/viewer/mac/metal_paint.h"

namespace {
// Average the source texels covered by the destination pixel. At reductions
// above 3:1 use a mip level first, bounding the cost to four bilinear samples.
constexpr char kShader[] = R"(
#include <metal_stdlib>
using namespace metal;

vertex float4 vertexMain(uint id [[vertex_id]]) {
  return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

// Catmull-Rom weights for the four texels around a source position.
float4 cubicWeights(float t) {
  float t2 = t * t, t3 = t2 * t;
  return float4(-0.5*t + t2 - 0.5*t3, 1.0 - 2.5*t2 + 1.5*t3,
            0.5*t + 2.0*t2 - 1.5*t3, -0.5*t2 + 0.5*t3);
}

fragment float4 fragmentMain(float4 pos [[position]],
                             texture2d<float> frame [[texture(0)]],
                             constant float4& viewport [[buffer(0)]],
                             constant uint& lod [[buffer(1)]]) {
  constexpr sampler s(coord::normalized, address::clamp_to_edge,
                      filter::linear, mip_filter::nearest);
  float2 size(frame.get_width(lod), frame.get_height(lod));
  float2 footprint = size / viewport.zw;
  if (all(footprint == 1.0)) {
    return float4(frame.read(uint2(pos.xy - viewport.xy)).rgb, 1.0);
  }
  if (all(footprint <= 1.0)) {
    float2 center = (pos.xy - viewport.xy) * footprint - 0.5;
    int2 first = int2(floor(center)) - 1;
    float4 wx = cubicWeights(fract(center.x)), wy = cubicWeights(fract(center.y));
    float3 rgb = 0.0;
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        int2 texel = clamp(first + int2(x, y), int2(0), int2(size) - 1);
        rgb += frame.read(uint2(texel)).rgb * wx[x] * wy[y];
      }
    }
    return float4(rgb, 1.0);
  }
  float2 lo = (floor(pos.xy) - viewport.xy) * footprint;
  float2 base = floor(lo), start = fract(lo), end = start + footprint;
  float2 w0 = min(1.0 - start, footprint);
  float2 w1 = clamp(end - 1.0, 0.0, 1.0);
  float2 w2 = clamp(end - 2.0, 0.0, 1.0);
  float2 w3 = clamp(end - 3.0, 0.0, 1.0);
  float2 a = w0 + w1, b = w2 + w3;
  float2 p = (base + 0.5 + w1 / max(a, 0.00001)) / size;
  float2 q = (base + 2.5 + w3 / max(b, 0.00001)) / size;
  float3 rgb = a.x*a.y*frame.sample(s, p, level(lod)).rgb
             + b.x*a.y*frame.sample(s, float2(q.x,p.y), level(lod)).rgb
             + a.x*b.y*frame.sample(s, float2(p.x,q.y), level(lod)).rgb
             + b.x*b.y*frame.sample(s, q, level(lod)).rgb;
  return float4(rgb / (footprint.x * footprint.y), 1.0);
}
)";
}  // namespace

@implementation WRDMetalScaler {
  id<MTLCommandQueue> _queue;
  id<MTLRenderPipelineState> _pipeline;
  id<MTLTexture> _source;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device {
  self = [super init];
  if (!self || !device) {
    return nil;
  }
  NSError* error = nil;
  id<MTLLibrary> library = [device newLibraryWithSource:@(kShader)
                                                options:nil
                                                  error:&error];
  if (!library) {
    NSLog(@"Metal shader: %@", error);
    return nil;
  }
  MTLRenderPipelineDescriptor* desc =
      [[MTLRenderPipelineDescriptor alloc] init];
  desc.vertexFunction = [library newFunctionWithName:@"vertexMain"];
  desc.fragmentFunction = [library newFunctionWithName:@"fragmentMain"];
  desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
  _pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&error];
  _queue = [device newCommandQueue];
  if (!_pipeline || !_queue) {
    NSLog(@"Metal setup: %@", error);
    return nil;
  }
  return self;
}

- (id<MTLCommandBuffer>)encodePixels:(const uint8_t*)pixels
                               width:(NSUInteger)width
                              height:(NSUInteger)height
                              stride:(NSUInteger)stride
                              target:(id<MTLTexture>)target
                            viewport:(MTLViewport)viewport {
  if (!pixels || !width || !height || width > 16384 || height > 16384 ||
      stride / 4 < width || viewport.width < 1 || viewport.height < 1 ||
      viewport.originX < 0 || viewport.originY < 0 ||
      viewport.originX + viewport.width > target.width ||
      viewport.originY + viewport.height > target.height ||
      target.pixelFormat != MTLPixelFormatBGRA8Unorm) {
    return nil;
  }
  uint32_t lod = 0;
  while ((width >> lod) > 3 * viewport.width ||
         (height >> lod) > 3 * viewport.height) {
    ++lod;
  }
  if (!_source || _source.width != width || _source.height != height ||
      _source.mipmapLevelCount != lod + 1) {
    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                     width:width
                                    height:height
                                 mipmapped:NO];
    desc.mipmapLevelCount = lod + 1;
    desc.storageMode = [_queue.device supportsFamily:MTLGPUFamilyApple1]
                           ? MTLStorageModeShared
                           : MTLStorageModeManaged;
    desc.usage = MTLTextureUsageShaderRead;
    _source = [_queue.device newTextureWithDescriptor:desc];
    if (!_source) {
      return nil;
    }
  }
  [_source replaceRegion:MTLRegionMake2D(0, 0, width, height)
             mipmapLevel:0
               withBytes:pixels
             bytesPerRow:stride];
  id<MTLCommandBuffer> command = [_queue commandBuffer];
  if (lod) {
    id<MTLBlitCommandEncoder> blit = [command blitCommandEncoder];
    if (!blit) {
      return nil;
    }
    [blit generateMipmapsForTexture:_source];
    [blit endEncoding];
  }
  MTLRenderPassDescriptor* pass =
      [MTLRenderPassDescriptor renderPassDescriptor];
  auto* color = pass.colorAttachments[0];
  color.texture = target;
  color.loadAction = MTLLoadActionClear;
  color.clearColor = MTLClearColorMake(0, 0, 0, 1);
  color.storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> encoder =
      [command renderCommandEncoderWithDescriptor:pass];
  if (!encoder) {
    return nil;
  }
  [encoder setRenderPipelineState:_pipeline];
  [encoder setViewport:viewport];
  [encoder setFragmentTexture:_source atIndex:0];
  const float rect[] = {static_cast<float>(viewport.originX),
                        static_cast<float>(viewport.originY),
                        static_cast<float>(viewport.width),
                        static_cast<float>(viewport.height)};
  [encoder setFragmentBytes:rect length:sizeof(rect) atIndex:0];
  [encoder setFragmentBytes:&lod length:sizeof(lod) atIndex:1];
  [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [encoder endEncoding];
  return command;
}
@end
