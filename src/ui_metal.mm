/*
Copyright (c) 2026 Jørgen Lind

  Permission is hereby granted, free of charge, to any person obtaining a copy of
  this software and associated documentation files (the "Software"), to deal in
  the Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
  of the Software, and to permit persons to whom the Software is furnished to do
  so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

// The Metal renderer (G94). It draws what the Vulkan renderer draws, with the same shader compiled
// to MSL by slangc (src/shaders/ui_msl.h) and built at run time: one instanced quad per prim, one
// draw per run, the run's constants set inline with setVertexBytes/setFragmentBytes as Vulkan
// pushes them. The window's CAMetalLayer and the offscreen image are sRGB, as Vulkan's targets are,
// so blending happens in linear space and the shader does not encode. The atlases are private
// textures written by a blit from a staging buffer in the frame's own command buffer, so Metal's
// hazard tracking orders each write after the frames still reading the texture.

#include "ui_renderer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include <vui/context.h>

#include "shaders/ui_msl.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

namespace vui::ui::detail
{
namespace
{
// The shader's Push block: what the Vulkan renderer pushes (ui_vulkan.cpp, push_t). slangc puts it
// at buffer 0 of both stages; the prims are buffer 1.
struct push_t
{
  float origin[2];
  float scale[2];
  float target[2];
  float encode_srgb;
  float zoom;
};
static_assert(sizeof(push_t) == 32);
constexpr NSUInteger push_index = 0;
constexpr NSUInteger prims_index = 1;

float to_linear(float c)
{
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

std::string text_of(NSString *text)
{
  if (!text)
    return {};
  const char *utf8 = [text UTF8String];
  return utf8 ? std::string(utf8) : std::string();
}

// `current` if it holds `bytes`, else a new shared buffer that does, its size doubled from 64 KiB.
id<MTLBuffer> grown(id<MTLDevice> device, id<MTLBuffer> current, std::size_t bytes)
{
  if (current && [current length] >= bytes)
    return current;
  NSUInteger capacity = 64 * 1024;
  while (capacity < bytes)
    capacity *= 2;
  return [device newBufferWithLength:capacity options:MTLResourceStorageModeShared];
}

// What one frame in flight owns: the CPU writes these, so they are reused only once the command
// buffer that last read them has completed.
struct frame_slot_t
{
  id<MTLBuffer> prims = nil;
  id<MTLBuffer> staging = nil;
  id<MTLCommandBuffer> last = nil;
};

// The pipeline, the atlases and the sampler: what the window and the offscreen image share.
class pipeline_t
{
public:
  bool create(id<MTLDevice> device, MTLPixelFormat format, std::string &why)
  {
    _device = device;
    _encode_srgb = format != MTLPixelFormatBGRA8Unorm_sRGB && format != MTLPixelFormatRGBA8Unorm_sRGB;

    MTLCompileOptions *options = [[MTLCompileOptions alloc] init];
    // The edge arithmetic needs what `precise` gives it elsewhere (G44): no fast math, and the
    // shader turns contraction off itself. fastMathEnabled = NO is these two, deprecated in macOS 15.
    if (@available(macOS 15.0, *))
    {
      options.mathMode = MTLMathModeSafe;
      options.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsPrecise;
    }
    else
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      options.fastMathEnabled = NO;
#pragma clang diagnostic pop
    }
    NSError *error = nil;
    NSString *source = [NSString stringWithUTF8String:shaders::ui_msl];
    id<MTLLibrary> library = [device newLibraryWithSource:source options:options error:&error];
    if (!library)
    {
      why = "the MSL shader did not compile: " + text_of([error localizedDescription]);
      return false;
    }
    id<MTLFunction> vertex = [library newFunctionWithName:@"vertexMain"];
    id<MTLFunction> fragment = [library newFunctionWithName:@"fragmentMain"];
    if (!vertex || !fragment)
    {
      why = "the MSL shader has no vertexMain or fragmentMain";
      return false;
    }

    MTLVertexDescriptor *vertices = [MTLVertexDescriptor vertexDescriptor];
    const struct
    {
      MTLVertexFormat format;
      std::size_t offset;
    } attributes[6] = {
      {MTLVertexFormatFloat4, offsetof(prim_t, x)},
      {MTLVertexFormatFloat4, offsetof(prim_t, radii)},
      {MTLVertexFormatFloat4, offsetof(prim_t, fill)},
      {MTLVertexFormatFloat4, offsetof(prim_t, border_color)},
      {MTLVertexFormatFloat2, offsetof(prim_t, border_width)},
      {MTLVertexFormatUInt, offsetof(prim_t, kind)},
    };
    for (NSUInteger i = 0; i < 6; ++i)
    {
      vertices.attributes[i].format = attributes[i].format;
      vertices.attributes[i].offset = attributes[i].offset;
      vertices.attributes[i].bufferIndex = prims_index;
    }
    vertices.layouts[prims_index].stride = sizeof(prim_t);
    vertices.layouts[prims_index].stepFunction = MTLVertexStepFunctionPerInstance;
    vertices.layouts[prims_index].stepRate = 1;

    MTLRenderPipelineDescriptor *info = [[MTLRenderPipelineDescriptor alloc] init];
    info.label = @"vui prims";
    info.vertexFunction = vertex;
    info.fragmentFunction = fragment;
    info.vertexDescriptor = vertices;
    // Premultiplied alpha: the shader multiplies, the blender only composites.
    MTLRenderPipelineColorAttachmentDescriptor *color = info.colorAttachments[0];
    color.pixelFormat = format;
    color.blendingEnabled = YES;
    color.rgbBlendOperation = MTLBlendOperationAdd;
    color.alphaBlendOperation = MTLBlendOperationAdd;
    color.sourceRGBBlendFactor = MTLBlendFactorOne;
    color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    _pipeline = [device newRenderPipelineStateWithDescriptor:info error:&error];
    if (!_pipeline)
    {
      why = "the render pipeline could not be made: " + text_of([error localizedDescription]);
      return false;
    }

    // The image atlas is read bilinearly and clamped (G55); the glyph atlas is read, not sampled.
    MTLSamplerDescriptor *sampler = [[MTLSamplerDescriptor alloc] init];
    sampler.minFilter = MTLSamplerMinMagFilterLinear;
    sampler.magFilter = MTLSamplerMinMagFilterLinear;
    sampler.mipFilter = MTLSamplerMipFilterNotMipmapped;
    sampler.sAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler.tAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler.rAddressMode = MTLSamplerAddressModeClampToEdge;
    _sampler = [device newSamplerStateWithDescriptor:sampler];
    if (!_sampler)
    {
      why = "the sampler could not be made";
      return false;
    }
    _coverage.format = MTLPixelFormatR8Unorm;
    _coverage.texel = 1;
    _images.format = MTLPixelFormatRGBA8Unorm_sRGB;
    _images.texel = 4;
    return true;
  }

  // Both atlases as `list` needs them: whatever changed is copied into `slot`'s staging buffer and
  // blitted into the textures, ahead of anything else in `commands`.
  bool upload_atlases(id<MTLCommandBuffer> commands, const display_list_t &list, frame_slot_t &slot)
  {
    upload_t coverage, images;
    if (!plan(_coverage, list.atlas, coverage) || !plan(_images, list.images, images))
      return false;
    // The image part starts on a 16-byte boundary, a multiple of every texel size.
    images.offset = (coverage.bytes + 15) & ~std::size_t(15);
    const std::size_t bytes = images.offset + images.bytes;
    if (bytes == 0)
      return true;
    slot.staging = grown(_device, slot.staging, bytes);
    if (!slot.staging)
      return false;
    id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
    if (!blit)
      return false;
    upload(_coverage, blit, slot.staging, list.atlas, coverage);
    upload(_images, blit, slot.staging, list.images, images);
    [blit endEncoding];
    return true;
  }

  // A frame was skipped, so a dirty rectangle went by unseen: upload the whole atlases next time.
  void forget_atlas() noexcept
  {
    _coverage.current = false;
    _images.current = false;
  }

  // A clear, then one instanced draw per run with the run's constants, into `target`, which is
  // list.framebuffer in size.
  bool draw(id<MTLCommandBuffer> commands, id<MTLTexture> target, const display_list_t &list, frame_slot_t &slot)
  {
    const std::size_t prim_bytes = list.prims.size_bytes();
    if (prim_bytes > 0)
    {
      slot.prims = grown(_device, slot.prims, prim_bytes);
      if (!slot.prims)
        return false;
      std::memcpy([slot.prims contents], list.prims.data(), prim_bytes);
    }
    const extent_t extent = list.framebuffer;
    const auto &bg = list.background;
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    // An sRGB target takes a linear clear colour and encodes it, as Vulkan's does.
    if (_encode_srgb)
      pass.colorAttachments[0].clearColor = MTLClearColorMake(bg.r, bg.g, bg.b, bg.a);
    else
      pass.colorAttachments[0].clearColor = MTLClearColorMake(to_linear(bg.r), to_linear(bg.g), to_linear(bg.b), bg.a);
    id<MTLRenderCommandEncoder> encoder = [commands renderCommandEncoderWithDescriptor:pass];
    if (!encoder)
      return false;
    if (!list.runs.empty() && prim_bytes > 0)
    {
      [encoder setRenderPipelineState:_pipeline];
      const MTLViewport viewport{0.0, 0.0, double(extent.width), double(extent.height), 0.0, 1.0};
      [encoder setViewport:viewport];
      [encoder setVertexBuffer:slot.prims offset:0 atIndex:prims_index];
      // slangc gives both stages every resource; only the fragment stage reads the textures.
      [encoder setVertexTexture:_coverage.texture atIndex:0];
      [encoder setVertexTexture:_images.texture atIndex:1];
      [encoder setVertexSamplerState:_sampler atIndex:0];
      [encoder setFragmentTexture:_coverage.texture atIndex:0];
      [encoder setFragmentTexture:_images.texture atIndex:1];
      [encoder setFragmentSamplerState:_sampler atIndex:0];
      push_t push{};
      push.scale[0] = list.logical.width > 0 ? float(extent.width) / float(list.logical.width) : list.scale;
      push.scale[1] = list.logical.height > 0 ? float(extent.height) / float(list.logical.height) : list.scale;
      push.target[0] = float(extent.width);
      push.target[1] = float(extent.height);
      push.encode_srgb = _encode_srgb ? 1.0f : 0.0f;
      for (const auto &run : list.runs)
      {
        // A clipping box's cut, in pixels and inside the framebuffer (G50).
        const float x0 = std::clamp(std::floor(run.clip[0] * push.scale[0]), 0.0f, float(extent.width));
        const float y0 = std::clamp(std::floor(run.clip[1] * push.scale[1]), 0.0f, float(extent.height));
        const float x1 = std::clamp(std::ceil(run.clip[2] * push.scale[0]), 0.0f, float(extent.width));
        const float y1 = std::clamp(std::ceil(run.clip[3] * push.scale[1]), 0.0f, float(extent.height));
        // This renderer keeps no chunks (G114) and so is given none: a run that names one is not
        // in the prims it was sent.
        if (x1 <= x0 || y1 <= y0 || run.count == 0 || run.chunk != 0)
          continue;
        // A texture of the program's own takes the image atlas's place for its draw (G107). One
        // that is not this device's to read is not drawn. The command buffer retains it, so it
        // lives until the GPU has drawn the frame.
        id<MTLTexture> shown = run.texture != 0 ? program_texture(list, run) : nil;
        if (run.texture != 0 && !shown)
          continue;
        const MTLScissorRect cut{NSUInteger(x0), NSUInteger(y0), NSUInteger(x1 - x0), NSUInteger(y1 - y0)};
        [encoder setScissorRect:cut];
        push.origin[0] = run.x;
        push.origin[1] = run.y;
        push.zoom = run.scale;
        [encoder setVertexBytes:&push length:sizeof(push) atIndex:push_index];
        [encoder setFragmentBytes:&push length:sizeof(push) atIndex:push_index];
        if (shown)
          [encoder setFragmentTexture:shown atIndex:1];
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:run.count baseInstance:run.first];
        if (shown)
          [encoder setFragmentTexture:_images.texture atIndex:1];
      }
    }
    [encoder endEncoding];
    return true;
  }

private:
  // The texture a texture run shows, or nil when it is not this renderer's to draw: one made for
  // another API, or on another device.
  [[nodiscard]] id<MTLTexture> program_texture(const display_list_t &list, const run_t &run) const
  {
    if (run.texture == 0 || run.texture > list.textures.size())
      return nil;
    const auto &texture = list.textures[run.texture - 1];
    if (texture.api != render_api_t::metal || !texture.handle)
      return nil;
    id<MTLTexture> object = (__bridge id<MTLTexture>)texture.handle;
    return [object device] == _device ? object : nil;
  }

  // One of the two atlases on the GPU: the glyph atlas (one byte a texel) or the image atlas (four).
  struct texture_t
  {
    MTLPixelFormat format = MTLPixelFormatInvalid;
    // Bytes per texel of `format`, which an atlas's own rows match.
    std::size_t texel = 1;
    id<MTLTexture> texture = nil;
    extent_t extent;
    // Holds generation `generation` with every dirty rectangle since applied.
    bool current = false;
    std::uint64_t generation = 0;
  };

  // What of an atlas the frame uploads, and from where in the staging buffer.
  struct upload_t
  {
    rect_t region;
    std::size_t offset = 0;
    std::size_t bytes = 0;
    bool empty = false;
  };

  // The atlas's texture as `view` needs it, made again if it grew, and what to upload into it. A
  // texture replaced while a frame still reads it lives on: the command buffer holds it.
  bool plan(texture_t &t, const atlas_view_t &view, upload_t &up)
  {
    up.empty = view.extent.width <= 0 || view.extent.height <= 0 || view.pixels.empty();
    const extent_t wanted = up.empty ? extent_t{1, 1} : view.extent;
    bool whole = !t.current || view.generation != t.generation;
    if (!t.texture || wanted != t.extent)
    {
      MTLTextureDescriptor *info = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t.format
                                                                                      width:NSUInteger(wanted.width)
                                                                                     height:NSUInteger(wanted.height)
                                                                                  mipmapped:NO];
      info.usage = MTLTextureUsageShaderRead;
      info.storageMode = MTLStorageModePrivate;
      t.texture = [_device newTextureWithDescriptor:info];
      if (!t.texture)
        return false;
      t.extent = wanted;
      whole = true;
    }
    // An empty atlas is a texel of zeros, written once.
    up.region = whole ? rect_t{0, 0, wanted.width, wanted.height} : (up.empty ? rect_t{} : view.dirty);
    up.bytes = up.region.width > 0 && up.region.height > 0 ? std::size_t(up.region.width) * std::size_t(up.region.height) * t.texel : 0;
    t.current = true;
    t.generation = view.generation;
    return true;
  }

  void upload(texture_t &t, id<MTLBlitCommandEncoder> blit, id<MTLBuffer> staging, const atlas_view_t &view, const upload_t &up)
  {
    if (up.bytes == 0)
      return;
    const std::size_t texel = t.texel;
    auto *out = static_cast<std::uint8_t *>([staging contents]) + up.offset;
    const auto &region = up.region;
    const std::size_t row = std::size_t(region.width) * texel;
    if (up.empty)
      std::memset(out, 0, up.bytes);
    else
    {
      for (int y = 0; y < region.height; ++y)
        std::memcpy(out + std::size_t(y) * row, &view.pixels[(std::size_t(region.y + y) * std::size_t(view.extent.width) + std::size_t(region.x)) * texel], row);
    }
    [blit copyFromBuffer:staging
               sourceOffset:up.offset
          sourceBytesPerRow:row
        sourceBytesPerImage:0
                 sourceSize:MTLSizeMake(NSUInteger(region.width), NSUInteger(region.height), 1)
                  toTexture:t.texture
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(NSUInteger(region.x), NSUInteger(region.y), 0)];
  }

  id<MTLDevice> _device = nil;
  id<MTLRenderPipelineState> _pipeline = nil;
  id<MTLSamplerState> _sampler = nil;
  texture_t _coverage;
  texture_t _images;
  bool _encode_srgb = false;
};

// ---- the window renderer: the window's CAMetalLayer, up to three frames in flight.
class metal_renderer_t final : public renderer_t
{
public:
  metal_renderer_t() = default;
  metal_renderer_t(const metal_renderer_t &) = delete;
  metal_renderer_t &operator=(const metal_renderer_t &) = delete;
  ~metal_renderer_t() override
  {
    for (auto &slot : _slots)
    {
      if (slot.last)
        [slot.last waitUntilCompleted];
    }
  }

  bool open(window_t &window, const std::optional<metal_device_t> &shared, std::string &why)
  {
    // The program's device when it lends one (G98), else the system's default. The command queue
    // is the renderer's own either way.
    _borrowed = shared && shared->device;
    _device = _borrowed ? (__bridge id<MTLDevice>)shared->device : MTLCreateSystemDefaultDevice();
    if (!_device)
    {
      why = "no Metal device";
      return false;
    }
    auto layer = vui::metal::create_layer(window);
    if (!layer)
    {
      why = "no CAMetalLayer for the window: " + layer.error().msg;
      return false;
    }
    _layer = (__bridge CAMetalLayer *)*layer;
    _view = (__bridge NSView *)window.native().view;
    _layer.device = _device;
    _layer.pixelFormat = MTLPixelFormatBGRA8Unorm_sRGB;
    _layer.framebufferOnly = YES;
    // Presented on the display's refresh, as Vulkan's FIFO is; nothing is read back.
    _layer.displaySyncEnabled = YES;
    // sRGB content, as MoltenVK tags a VK_COLOR_SPACE_SRGB_NONLINEAR_KHR swapchain.
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    _layer.colorspace = srgb;
    CGColorSpaceRelease(srgb);
    _queue = [_device newCommandQueue];
    if (!_queue)
    {
      why = "no Metal command queue";
      return false;
    }
    _name = text_of([_device name]);
    return _pipeline.create(_device, MTLPixelFormatBGRA8Unorm_sRGB, why);
  }

  [[nodiscard]] std::string describe() const override
  {
    return "metal: " + _name + (_borrowed ? " (the program's device)" : "");
  }

  [[nodiscard]] bool presented() const noexcept override
  {
    return _presented;
  }

  bool render(const display_list_t &list) override
  {
    _presented = false;
    if (_lost->load())
      return false;
    if (list.framebuffer.width <= 0 || list.framebuffer.height <= 0)
    {
      _pipeline.forget_atlas();
      return true;
    }
    @autoreleasepool
    {
      frame_slot_t &slot = _slots[_next];
      _next = (_next + 1) % _slots.size();
      if (slot.last)
      {
        [slot.last waitUntilCompleted];
        slot.last = nil;
      }
      id<MTLCommandBuffer> commands = [_queue commandBuffer];
      if (!commands)
        return false;
      // The atlases go first, and are committed whether or not a drawable comes, so what the list
      // changed in them is never lost.
      if (!_pipeline.upload_atlases(commands, list, slot))
        return false;
      const CGSize size = CGSizeMake(list.framebuffer.width, list.framebuffer.height);
      if (!CGSizeEqualToSize(_layer.drawableSize, size))
        _layer.drawableSize = size;
      id<CAMetalDrawable> drawable = [_layer nextDrawable];
      // No drawable (the window is hidden, or none came in time) or one of another size: the frame is
      // skipped, and the next one draws.
      const bool drawn = drawable && [drawable.texture width] == NSUInteger(list.framebuffer.width) && [drawable.texture height] == NSUInteger(list.framebuffer.height);
      if (drawn && !_pipeline.draw(commands, drawable.texture, list, slot))
        return false;
      // While the user drags the window's edge, the window server shows the new frame size with
      // the next Core Animation transaction. A drawable presented on its own shows up a refresh
      // before or after it, and the picture is stretched or cut against the frame, so during a
      // live resize the drawable is presented inside the transaction instead, once the GPU has the
      // frame scheduled.
      const bool resizing = [_view inLiveResize];
      if (_layer.presentsWithTransaction != resizing)
        _layer.presentsWithTransaction = resizing;
      if (drawn && !resizing)
        [commands presentDrawable:drawable];
      // A lost GPU -- an external one unplugged -- fails every command buffer from then on (G88).
      auto lost = _lost;
      [commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
        if ([done status] == MTLCommandBufferStatusError && [[done error] code] == NSInteger(MTLCommandBufferErrorDeviceRemoved))
          lost->store(true);
      }];
      [commands commit];
      slot.last = commands;
      if (drawn && resizing)
      {
        [commands waitUntilScheduled];
        [drawable present];
      }
      _presented = drawn;
    }
    return true;
  }

private:
  id<MTLDevice> _device = nil;
  bool _borrowed = false;
  id<MTLCommandQueue> _queue = nil;
  CAMetalLayer *_layer = nil;
  NSView *_view = nil;
  pipeline_t _pipeline;
  std::array<frame_slot_t, 3> _slots;
  std::size_t _next = 0;
  bool _presented = false;
  std::shared_ptr<std::atomic<bool>> _lost = std::make_shared<std::atomic<bool>>(false);
  std::string _name;
};
} // namespace

std::unique_ptr<renderer_t> make_metal_renderer(window_t &window, const std::optional<metal_device_t> &shared, std::string &why)
{
  auto renderer = std::make_unique<metal_renderer_t>();
  if (!renderer->open(window, shared, why))
    return nullptr;
  return renderer;
}

// Render display lists one after another into a texture of our own, through the pipeline the
// window uses, and read back the last.
std::optional<offscreen_image_t> render_offscreen_metal(std::span<const display_list_t> lists, std::string &why, const metal_device_t *shared)
{
  if (lists.empty() || lists.back().framebuffer.width <= 0 || lists.back().framebuffer.height <= 0)
  {
    why = "empty framebuffer";
    return std::nullopt;
  }
  const display_list_t &list = lists.back();
  for (const auto &each : lists)
  {
    if (each.framebuffer != list.framebuffer)
    {
      why = "the lists differ in size";
      return std::nullopt;
    }
  }
  @autoreleasepool
  {
    id<MTLDevice> device = shared && shared->device ? (__bridge id<MTLDevice>)shared->device : MTLCreateSystemDefaultDevice();
    if (!device)
    {
      why = "no Metal device";
      return std::nullopt;
    }
    id<MTLCommandQueue> queue = [device newCommandQueue];
    if (!queue)
    {
      why = "no Metal command queue";
      return std::nullopt;
    }
    const MTLPixelFormat format = MTLPixelFormatRGBA8Unorm_sRGB;
    pipeline_t pipeline;
    if (!pipeline.create(device, format, why))
      return std::nullopt;
    const NSUInteger width = NSUInteger(list.framebuffer.width);
    const NSUInteger height = NSUInteger(list.framebuffer.height);
    MTLTextureDescriptor *info = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
    info.usage = MTLTextureUsageRenderTarget;
    info.storageMode = MTLStorageModePrivate;
    id<MTLTexture> target = [device newTextureWithDescriptor:info];
    const NSUInteger row = width * 4;
    id<MTLBuffer> readback = [device newBufferWithLength:row * height options:MTLResourceStorageModeShared];
    if (!target || !readback)
    {
      why = "the offscreen image could not be made";
      return std::nullopt;
    }
    // Each list is drawn and waited for, so the atlas sees each one's dirty rectangle and one slot
    // serves them all.
    frame_slot_t slot;
    for (std::size_t i = 0; i < lists.size(); ++i)
    {
      id<MTLCommandBuffer> commands = [queue commandBuffer];
      if (!commands || !pipeline.upload_atlases(commands, lists[i], slot) || !pipeline.draw(commands, target, lists[i], slot))
      {
        why = "a frame could not be recorded";
        return std::nullopt;
      }
      if (i + 1 == lists.size())
      {
        id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
        if (!blit)
        {
          why = "the readback could not be recorded";
          return std::nullopt;
        }
        [blit copyFromTexture:target
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(width, height, 1)
                            toBuffer:readback
                   destinationOffset:0
              destinationBytesPerRow:row
            destinationBytesPerImage:0];
        [blit endEncoding];
      }
      [commands commit];
      [commands waitUntilCompleted];
      if ([commands status] != MTLCommandBufferStatusCompleted)
      {
        why = "the frame failed on the GPU: " + text_of([[commands error] localizedDescription]);
        return std::nullopt;
      }
    }
    offscreen_image_t out;
    out.extent = list.framebuffer;
    out.device = text_of([device name]);
    out.rgba.resize(std::size_t(row * height));
    std::memcpy(out.rgba.data(), [readback contents], out.rgba.size());
    return out;
  }
}
} // namespace vui::ui::detail

namespace vui::ui
{
namespace
{
// Whether sampling `format` gives linear light: an sRGB format, which the sampler decodes, or a
// float one, which is taken to hold it. Any other holds what a screen is sent.
bool samples_linear(MTLPixelFormat format) noexcept
{
  switch (format)
  {
  case MTLPixelFormatRGBA8Unorm_sRGB:
  case MTLPixelFormatBGRA8Unorm_sRGB:
  case MTLPixelFormatBC1_RGBA_sRGB:
  case MTLPixelFormatBC2_RGBA_sRGB:
  case MTLPixelFormatBC3_RGBA_sRGB:
  case MTLPixelFormatBC7_RGBAUnorm_sRGB:
  case MTLPixelFormatBC6H_RGBFloat:
  case MTLPixelFormatBC6H_RGBUfloat:
  case MTLPixelFormatRGBA32Float:
  case MTLPixelFormatRGBA16Float:
  case MTLPixelFormatRG11B10Float:
  case MTLPixelFormatRGB9E5Float:
  case MTLPixelFormatRG32Float:
  case MTLPixelFormatRG16Float:
  case MTLPixelFormatR32Float:
  case MTLPixelFormatR16Float: return true;
  default: return false;
  }
}

// What the shader's texture2d<float> may not read: integer formats, and depth and stencil.
bool samples_as_float(MTLPixelFormat format) noexcept
{
  switch (format)
  {
  case MTLPixelFormatR8Uint:
  case MTLPixelFormatR8Sint:
  case MTLPixelFormatR16Uint:
  case MTLPixelFormatR16Sint:
  case MTLPixelFormatRG8Uint:
  case MTLPixelFormatRG8Sint:
  case MTLPixelFormatR32Uint:
  case MTLPixelFormatR32Sint:
  case MTLPixelFormatRG16Uint:
  case MTLPixelFormatRG16Sint:
  case MTLPixelFormatRGBA8Uint:
  case MTLPixelFormatRGBA8Sint:
  case MTLPixelFormatRGB10A2Uint:
  case MTLPixelFormatRG32Uint:
  case MTLPixelFormatRG32Sint:
  case MTLPixelFormatRGBA16Uint:
  case MTLPixelFormatRGBA16Sint:
  case MTLPixelFormatRGBA32Uint:
  case MTLPixelFormatRGBA32Sint:
  case MTLPixelFormatDepth32Float:
  case MTLPixelFormatStencil8:
  case MTLPixelFormatDepth32Float_Stencil8:
  case MTLPixelFormatX32_Stencil8: return false;
  default: return true;
  }
}
} // namespace

native_texture_t metal_texture(void *texture)
{
  native_texture_t out;
  if (!texture)
    return out;
  id<MTLTexture> object = (__bridge id<MTLTexture>)texture;
  // The shader samples a plain 2D texture; one that cannot be sampled, or is anything else, is
  // shown as nothing rather than handed to Metal to refuse.
  if ([object textureType] != MTLTextureType2D || [object isFramebufferOnly] || ([object usage] & MTLTextureUsageShaderRead) == 0 || !samples_as_float([object pixelFormat]))
    return out;
  out.api = render_api_t::metal;
  out.handle = texture;
  out.encoded = !samples_linear([object pixelFormat]);
  // Retained here and released when the last copy of `out` goes.
  out.keep = std::shared_ptr<const void>(CFBridgingRetain(object), [](const void *held) { CFRelease(held); });
  return out;
}
} // namespace vui::ui
