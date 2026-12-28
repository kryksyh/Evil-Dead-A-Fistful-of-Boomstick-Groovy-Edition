// The NV2A executor owns this backend. SDL still owns the window and input.
// The executor calls syncFrame before it snapshots the completed guest surface.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>
#include "material.h"
#include "d3d/d3d8_swizzle.h"
extern "C" {
#include "kernel/nv2a_backend.h"
}

namespace {
constexpr char shaderSource[] =
#include "nv2a_shader.inc"
;
static_assert(sizeof(Nv2aVertex) == 100 && offsetof(Nv2aVertex, texcoord) == 32);
static_assert(sizeof(Nv2aCombiner) == 54 * sizeof(uint32_t));
struct PixelState {
    Nv2aCombiner regs;
    uint32_t fog, alphaFunc, alphaRef, combiners;
};

using Texture = id<MTLTexture>;
using Pipeline = id<MTLRenderPipelineState>;
using Sampler = id<MTLSamplerState>;
using Depth = id<MTLDepthStencilState>;
constexpr auto colorFormat = MTLPixelFormatBGRA8Unorm;
constexpr auto depthFormat = MTLPixelFormatDepth32Float_Stencil8;
id<MTLDevice> device;
id<MTLCommandQueue> queue;
id<MTLFunction> vertexShader, pixelShader, simpleShader;
id<MTLCommandBuffer> commands;
id<MTLRenderCommandEncoder> encoder;
id<MTLBuffer> vertices;
NSUInteger cursor;
Texture white, currentColor, currentDepth;
uint64_t frame;

struct Surface {
    Texture image;
    uint32_t pitch, bpp;
    uint64_t lastUse;
};
struct Image {
    Texture image;
    std::vector<uint8_t> bytes;
    std::array<uint8_t, 1024> palette;
    uint64_t lastUse;
};
std::map<uint32_t, Surface> colors, depths;
std::map<std::array<uint32_t, 6>, Image> images;
std::map<std::array<uint32_t, 6>, Pipeline> pipelines;
std::map<std::array<uint32_t, 8>, Depth> depthStates;
std::map<std::array<uint32_t, 4>, Sampler> samplers;

MTLBlendFactor blend(unsigned f, bool alpha) {
    switch (f) {
        case 0: return MTLBlendFactorZero;
        case 0x300: return alpha ? MTLBlendFactorSourceAlpha : MTLBlendFactorSourceColor;
        case 0x301: return alpha ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorOneMinusSourceColor;
        case 0x302: return MTLBlendFactorSourceAlpha;
        case 0x303: return MTLBlendFactorOneMinusSourceAlpha;
        case 0x304: return MTLBlendFactorDestinationAlpha;
        case 0x305: return MTLBlendFactorOneMinusDestinationAlpha;
        case 0x306: return alpha ? MTLBlendFactorDestinationAlpha : MTLBlendFactorDestinationColor;
        case 0x307: return alpha ? MTLBlendFactorOneMinusDestinationAlpha : MTLBlendFactorOneMinusDestinationColor;
        case 0x308: return alpha ? MTLBlendFactorOne : MTLBlendFactorSourceAlphaSaturated;
        case 0x8001: return alpha ? MTLBlendFactorBlendAlpha : MTLBlendFactorBlendColor;
        case 0x8002: return alpha ? MTLBlendFactorOneMinusBlendAlpha : MTLBlendFactorOneMinusBlendColor;
        case 0x8003: return MTLBlendFactorBlendAlpha;
        case 0x8004: return MTLBlendFactorOneMinusBlendAlpha;
        default: return MTLBlendFactorOne;
    }
}

Pipeline pipeline(const Nv2aRenderState &r, bool simple) {
    auto &cached = pipelines[{r.color_mask, r.blend_enable, r.blend_src, r.blend_dst, r.blend_eq, simple}];
    if (cached) return cached;
    auto *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = vertexShader;
    d.fragmentFunction = simple ? simpleShader : pixelShader;
    d.depthAttachmentPixelFormat = d.stencilAttachmentPixelFormat = depthFormat;
    auto *a = d.colorAttachments[0];
    a.pixelFormat = colorFormat;
    a.writeMask = MTLColorWriteMask(((r.color_mask & 0x10000) ? MTLColorWriteMaskRed : 0) |
        ((r.color_mask & 0x100) ? MTLColorWriteMaskGreen : 0) |
        ((r.color_mask & 1) ? MTLColorWriteMaskBlue : 0) |
        ((r.color_mask & 0x1000000) ? MTLColorWriteMaskAlpha : 0));
    if (r.blend_enable) {
        a.blendingEnabled = YES;
        a.sourceRGBBlendFactor = blend(r.blend_src, false);
        a.destinationRGBBlendFactor = blend(r.blend_dst, false);
        a.sourceAlphaBlendFactor = blend(r.blend_src, true);
        a.destinationAlphaBlendFactor = blend(r.blend_dst, true);
        a.rgbBlendOperation = a.alphaBlendOperation =
            r.blend_eq == 0x800a ? MTLBlendOperationSubtract :
            r.blend_eq == 0x800b ? MTLBlendOperationReverseSubtract :
            r.blend_eq == 0x8007 ? MTLBlendOperationMin :
            r.blend_eq == 0x8008 ? MTLBlendOperationMax : MTLBlendOperationAdd;
    }
    NSError *error = nil;
    cached = [device newRenderPipelineStateWithDescriptor:d error:&error];
    if (!cached) std::fprintf(stderr, "[Metal] Pipeline failed: %s\n", error.localizedDescription.UTF8String);
    return cached;
}

MTLCompareFunction compare(uint32_t func) {
    return func >= 0x200 && func <= 0x207 ? MTLCompareFunction(func - 0x200) : MTLCompareFunctionAlways;
}
MTLStencilOperation stencilOp(uint32_t op) {
    switch (op) {
        case 0: return MTLStencilOperationZero;
        case 0x1e01: return MTLStencilOperationReplace;
        case 0x1e02: return MTLStencilOperationIncrementClamp;
        case 0x1e03: return MTLStencilOperationDecrementClamp;
        case 0x150a: return MTLStencilOperationInvert;
        case 0x8507: return MTLStencilOperationIncrementWrap;
        case 0x8508: return MTLStencilOperationDecrementWrap;
        default: return MTLStencilOperationKeep;
    }
}

Depth depthState(const Nv2aRenderState &r) {
    auto &cached = depthStates[{r.depth_test_enable ? r.depth_func : 0, r.depth_write,
        r.stencil_enable ? r.stencil_func : 0, r.stencil_func_mask, r.stencil_write_mask,
        r.stencil_fail, r.stencil_zfail, r.stencil_zpass}];
    if (cached) return cached;
    auto *d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = r.depth_test_enable ? compare(r.depth_func) : MTLCompareFunctionAlways;
    d.depthWriteEnabled = r.depth_write != 0;
    if (r.stencil_enable) {
        auto *s = [MTLStencilDescriptor new];
        s.readMask = r.stencil_func_mask;
        s.writeMask = r.stencil_write_mask;
        s.stencilCompareFunction = compare(r.stencil_func);
        s.stencilFailureOperation = stencilOp(r.stencil_fail);
        s.depthFailureOperation = stencilOp(r.stencil_zfail);
        s.depthStencilPassOperation = stencilOp(r.stencil_zpass);
        d.frontFaceStencil = d.backFaceStencil = s;
    }
    cached = [device newDepthStencilStateWithDescriptor:d];
    return cached;
}

MTLSamplerAddressMode address(unsigned mode) {
    if (mode == 1) return MTLSamplerAddressModeRepeat;
    if (mode == 2) return MTLSamplerAddressModeMirrorRepeat;
    if (mode == 4) return MTLSamplerAddressModeClampToZero;
    return MTLSamplerAddressModeClampToEdge;
}

Sampler sampler(const Nv2aTexture *t) {
    unsigned u = t ? t->addr_u : 3, v = t ? t->addr_v : 3;
    unsigned min = t ? (t->filter >> 16) & 255 : 0, mag = t ? (t->filter >> 24) & 15 : 0;
    auto &cached = samplers[{u, v, min, mag}];
    if (!cached) {
        auto *d = [MTLSamplerDescriptor new];
        d.sAddressMode = address(u);
        d.tAddressMode = address(v);
        d.minFilter = (min == 2 || min == 4 || min == 6) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        d.magFilter = mag == 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        cached = [device newSamplerStateWithDescriptor:d];
    }
    return cached;
}

Texture texture(unsigned w, unsigned h, bool target, bool depth = false) {
    auto *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:depth ? depthFormat : colorFormat
        width:w height:h mipmapped:NO];
    d.storageMode = depth ? MTLStorageModePrivate : MTLStorageModeShared;
    d.usage = !target ? MTLTextureUsageShaderRead : depth ? MTLTextureUsageRenderTarget :
        MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    return [device newTextureWithDescriptor:d];
}

Texture image(const Nv2aTexture *t) {
    if (!t || !t->width || !t->height || t->width > 4096 || t->height > 4096) return white;
    auto rt = colors.find(t->offset);
    if (rt != colors.end() && rt->second.image != currentColor && rt->second.lastUse + 2 >= frame)
        return rt->second.image;
    auto &item = images[{t->offset, t->width, t->height, t->pitch, t->color, t->palette}];
    // The title submits individual glyphs and particles from the same
    // atlas. Validate tiled assets once per frame. Recheck linear surfaces
    // and palettes on every use because the title updates them in place.
    if (item.image && item.lastUse == frame && t->color != 0x0b &&
        (d3d8_format_is_swizzled(t->color) || d3d8_format_dxt_block_bytes(t->color)))
        return item.image;
    uint32_t size = 0;
    const uint8_t *palette = nullptr;
    const uint8_t *src = nv2a_backend_texture_bytes(t, &size, &palette);
    if (!src || size > 64u * 1024 * 1024) return white;
    if (item.image && item.bytes.size() == size &&
        ((palette && item.lastUse == frame) || !std::memcmp(src, item.bytes.data(), size)) &&
        (!palette || !std::memcmp(palette, item.palette.data(), item.palette.size()))) {
        item.lastUse = frame;
        return item.image;
    }

    // Allocate on change. Earlier commands may still reference the previous
    // version of a texture at this same guest address.
    std::vector<uint32_t> pixels(size_t(t->width) * t->height);
    if (!nv2a_backend_decode_texture(t, pixels.data())) return white;
    Texture result = texture(t->width, t->height, false);
    if (!result) return white;
    [result replaceRegion:MTLRegionMake2D(0, 0, t->width, t->height) mipmapLevel:0
                withBytes:pixels.data() bytesPerRow:t->width * 4];
    item.bytes.assign(src, src + size);
    if (palette) std::memcpy(item.palette.data(), palette, item.palette.size());
    item.image = result;
    item.lastUse = frame;
    return result;
}

bool beginPass(const Nv2aSurface &s, const Nv2aRenderState &r,
               uint32_t clear = 0, uint32_t argb = 0, uint32_t z = 0) {
    if (!s.color_va || !s.width || !s.height || s.width > 4096 || s.height > 4096) return false;
    auto &color = colors[s.color_va];
    auto &depth = depths[r.zeta_va];
    if (!color.image || color.image.width != s.width || color.image.height != s.height) {
        color.image = texture(s.width, s.height, true);
        clear |= 0xf0;
    }
    if (!depth.image || depth.image.width != s.width || depth.image.height != s.height) {
        depth.image = texture(s.width, s.height, true, true);
        if (!(clear & 1)) z |= 0xffffff00;
        clear |= 3;
    }
    if (!color.image || !depth.image) return false;
    color.bpp = s.bytes_per_pixel;
    color.pitch = s.pitch;
    color.lastUse = depth.lastUse = frame;
    if (!clear && encoder && currentColor == color.image && currentDepth == depth.image) return true;
    [encoder endEncoding];
    if (!commands) commands = [queue commandBuffer];
    currentColor = color.image;
    currentDepth = depth.image;
    auto *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    auto *a = pass.colorAttachments[0];
    a.texture = currentColor;
    a.loadAction = clear & 0xf0 ? MTLLoadActionClear : MTLLoadActionLoad;
    a.storeAction = MTLStoreActionStore;
    a.clearColor = MTLClearColorMake(((argb >> 16) & 255) / 255., ((argb >> 8) & 255) / 255.,
                                     (argb & 255) / 255., (argb >> 24) / 255.);
    pass.depthAttachment.texture = currentDepth;
    pass.depthAttachment.loadAction = clear & 1 ? MTLLoadActionClear : MTLLoadActionLoad;
    pass.depthAttachment.storeAction = MTLStoreActionStore;
    pass.depthAttachment.clearDepth = ((s.format >> 4) & 15) == 1 ? (z & 65535) / 65535. : (z >> 8) / 16777215.;
    pass.stencilAttachment.texture = currentDepth;
    pass.stencilAttachment.loadAction = clear & 2 ? MTLLoadActionClear : MTLLoadActionLoad;
    pass.stencilAttachment.storeAction = MTLStoreActionStore;
    pass.stencilAttachment.clearStencil = z & 255;
    encoder = [commands renderCommandEncoderWithDescriptor:pass];
    return encoder != nil;
}

void clearSurface(const Nv2aSurface *s, const Nv2aRenderState *r, uint32_t flags, uint32_t argb, uint32_t z) {
    @autoreleasepool {
        beginPass(*s, *r, flags, argb, z);
    }
}

void draw(const Nv2aSurface *s, const Nv2aBatch *b) {
    @autoreleasepool {
        const auto &r = *b->state;
        if (!b->count || (r.cull_enable && r.cull_face == 0x408) || !beginPass(*s, r)) return;
        const auto *rc = b->combiner;
        bool simple = !rc || boomstick::material(rc->control, rc->stage_program, rc->final0, rc->final1,
            rc->color_icw[0], rc->alpha_icw[0], rc->color_ocw[0], rc->alpha_ocw[0]) != boomstick::Material::general;
        Pipeline state = pipeline(r, simple);
        if (!state) return;
        [encoder setRenderPipelineState:state];
        [encoder setDepthStencilState:depthState(r)];
        [encoder setStencilReferenceValue:r.stencil_ref];
        [encoder setCullMode:!r.cull_enable ? MTLCullModeNone :
            r.cull_face == 0x404 ? MTLCullModeFront : MTLCullModeBack];
        [encoder setFrontFacingWinding:r.front_face == 0x901 ? MTLWindingCounterClockwise : MTLWindingClockwise];
        if (r.blend_enable) {
            uint32_t c = r.blend_color;
            [encoder setBlendColorRed:((c >> 16) & 255) / 255.f green:((c >> 8) & 255) / 255.f
                                 blue:(c & 255) / 255.f alpha:(c >> 24) / 255.f];
        }
        NSUInteger bytes = b->count * sizeof(Nv2aVertex);
        if (cursor + bytes > vertices.length) {
            vertices = [device newBufferWithLength:std::max<NSUInteger>(bytes, 4 * 1024 * 1024)
                                           options:MTLResourceStorageModeShared];
            if (!vertices) return;
            cursor = 0;
        }
        std::memcpy(static_cast<uint8_t *>(vertices.contents) + cursor, b->vertices, bytes);
        [encoder setVertexBuffer:vertices offset:cursor atIndex:0];
        cursor += (bytes + 15) & ~NSUInteger(15);
        const float scale[] = {2.f / s->width, 2.f / s->height,
            ((s->format >> 4) & 15) == 1 ? 1.f / 65535 : 1.f / 16777215, 0};
        [encoder setVertexBytes:scale length:sizeof(scale) atIndex:1];
        PixelState p{};
        if (b->combiner) p.regs = *b->combiner;
        else p.regs.stage_program = b->texture ? 1 : 0;
        p.combiners = b->combiner != nullptr;
        p.fog = b->fog_color;
        p.alphaFunc = r.alpha_test_enable ? r.alpha_func : 0;
        p.alphaRef = r.alpha_ref & 255;
        [encoder setFragmentBytes:&p length:sizeof(p) atIndex:0];
        for (unsigned i = 0; i < (simple ? 1u : 4u); ++i) {
            const auto *t = ((p.regs.stage_program >> (5*i)) & 31) ? b->stages[i] : nullptr;
            [encoder setFragmentTexture:image(t) atIndex:i];
            [encoder setFragmentSamplerState:sampler(t) atIndex:i];
        }
        [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:b->count];
    }
}

void copyFrame(uint32_t va, const Surface &s) {
    const NSUInteger w = s.image.width, h = s.image.height;
    if ((s.bpp != 4 && s.bpp != 2) || s.pitch < w * s.bpp) return;
    auto *dst = nv2a_backend_surface_memory(va, (h - 1) * s.pitch + w * s.bpp);
    if (!dst) return;
    auto region = MTLRegionMake2D(0, 0, w, h);
    if (s.bpp == 4) {
        [s.image getBytes:dst bytesPerRow:s.pitch fromRegion:region mipmapLevel:0];
    } else {
        std::vector<uint32_t> pixels(w * h);
        [s.image getBytes:pixels.data() bytesPerRow:w * 4 fromRegion:region mipmapLevel:0];
        for (NSUInteger y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<uint16_t *>(dst + y * s.pitch);
            for (NSUInteger x = 0; x < w; ++x) {
                uint32_t c = pixels[y*w + x];
                row[x] = ((c >> 8) & 0xf800) | ((c >> 5) & 0x7e0) | ((c >> 3) & 31);
            }
        }
    }
}

void syncFrame() {
    @autoreleasepool {
        [encoder endEncoding];
        encoder = nil;
        [commands commit];
        [commands waitUntilCompleted];
        if (commands.status == MTLCommandBufferStatusError)
            std::fprintf(stderr, "[Metal] Frame error: %s\n", commands.error.localizedDescription.UTF8String);
        auto it = colors.find(nv2a_backend_scanout_address());
        if (it != colors.end()) copyFrame(it->first, it->second);
        commands = nil;
        currentColor = currentDepth = nil;
        cursor = 0;
        ++frame;
        static const bool timing = std::getenv("RECOMP_GPU_TIMING") != nullptr;
        if (timing) {
            using clock = std::chrono::steady_clock;
            static auto previous = clock::now();
            static uint64_t count = 0;
            ++count;
            double elapsed = std::chrono::duration<double>(clock::now() - previous).count();
            if (elapsed >= 1.) {
                std::fprintf(stderr, "[Metal] %.1f frames/s, %zu textures\n", count / elapsed, images.size());
                previous = clock::now();
                count = 0;
            }
        }
        if (frame % 60 == 0) {
            auto expire = [](auto &cache) {
                for (auto it = cache.begin(); it != cache.end();)
                    if (it->second.lastUse + 120 < frame) it = cache.erase(it);
                    else ++it;
            };
            expire(images);
            expire(colors);
            expire(depths);
        }
    }
}
} // namespace

bool start_metal_renderer() {
    @autoreleasepool {
        device = MTLCreateSystemDefaultDevice();
        queue = [device newCommandQueue];
        NSError *error = nil;
        auto library = [device newLibraryWithSource:[NSString stringWithUTF8String:shaderSource]
                                            options:nil error:&error];
        vertexShader = [library newFunctionWithName:@"transform"];
        pixelShader = [library newFunctionWithName:@"shade"];
        simpleShader = [library newFunctionWithName:@"shadeSingle"];
        white = texture(1, 1, false);
        Nv2aRenderState initial{};
        initial.color_mask = 0x01010101;
        if (!queue || !vertexShader || !pixelShader || !simpleShader || !white ||
            !pipeline(initial, false) || !pipeline(initial, true)) {
            std::fprintf(stderr, "[Metal] Using CPU renderer: %s\n",
                error ? error.localizedDescription.UTF8String : "device or pipeline unavailable");
            return false;
        }
        uint32_t pixel = 0xffffffff;
        [white replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&pixel bytesPerRow:4];
        static const Nv2aBackend backend = {clearSurface, draw, nullptr};
        nv2a_backend_register_with_present_sync(&backend, syncFrame);
        std::fprintf(stderr, "[Metal] NV2A renderer on %s\n", device.name.UTF8String);
        return true;
    }
}
