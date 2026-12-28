#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <map>
#include <tuple>
#include <vector>
#include <windows.h>
#include <wrl/client.h>
extern "C"
{
#include "kernel/nv2a_backend.h"
#include "kernel/kernel.h"
#include "apu/apu_xaudio2.h"
#include "platform/host_time.h"
    void xbox_FramebufferConfigureHostSize(uint32_t, uint32_t);
    unsigned xbox_FramebufferClientExtent(void);
    void xbox_FramebufferPublishHostAt(const void *, uint32_t, uint32_t, uint32_t, uint64_t);
}
#include "d3d/d3d8_swizzle.h"
#include "level_shaders.h"
#include "material.h"
#include "ash_textures.h"
#include "wardrobe_detail.h"
#include "ui_textures.h"
#include "controller_input.h"
#include "frontend_settings.h"
#include "frame_interpolation.h"
#include "player_controls.h"
#include "debug_menu.h"
#include "town_backdrop.h"
#include "stage_lighting.h"
#include "stage_shadows.h"
#include "museum_gallery.h"
#include "crystal_lake.h"
#include "wardrobe_portal.h"
#include "sword_lightning.h"
#include "survival_arena.h"
#include "survival.h"
#include "survival_pages.h"
void draw_survival_walls(ID3D11Device *,ID3D11DeviceContext *,const Nv2aSurface &,
                         const survival::Arena &,const stage_camera::Snapshot &,float,float);
#include "story_progress.h"
#include "scene_reflections.h"
#ifdef HAVE_BOSS_DISC_ART
#include "boss_disc_art.h"
#endif

using Microsoft::WRL::ComPtr;
namespace
{
ComPtr<ID3D11Device> device;
ComPtr<ID3D11DeviceContext> ctx;
SceneReflections reflections;
StageShadows stageShadows;
ComPtr<ID3D11VertexShader> vs, screenVertex;
ComPtr<ID3D11PixelShader> fxaa, downsample, guestPixel, cameraFrame, cameraDownsample;
ComPtr<ID3D11PixelShader> ps, vertexMaterial, constantMaterial, solidMaterial, resolve, screenGlyph;
ComPtr<ID3D11PixelShader> stageCombiner,stageVertex,stageResolve;
ComPtr<ID3D11InputLayout> layout;
ComPtr<ID3D11Buffer> vertices, constants;
unsigned vertexCapacity, vertexCursor;
bool highDefinition;
unsigned outputWidth = 1920, outputHeight = 1080;
struct Target
{
    unsigned width = 0, height = 0, hostWidth = 0, hostHeight = 0;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> actorTarget;
    ComPtr<ID3D11ShaderResourceView> actorView;
    unsigned maskFrame=~0u;
    ComPtr<ID3D11Texture2D> ink;
    ComPtr<ID3D11RenderTargetView> inkTarget;
    ComPtr<ID3D11ShaderResourceView> inkView;
    unsigned inkFrame=~0u, antialiasFrame=~0u;
    unsigned pitch = 0;
    std::vector<unsigned> guestSampleX;
    bool dirty = false;
};
std::map<uint32_t, Target> targets;
using DepthKey = std::tuple<unsigned, unsigned, unsigned>;
struct DepthTarget {
    ComPtr<ID3D11DepthStencilView> view;
    ComPtr<ID3D11ShaderResourceView> sampled;
};
std::map<DepthKey,DepthTarget> depths;
ComPtr<ID3D11PixelShader> highlights,blurX,blurY,contactShadows,lightComposite;
unsigned finishedLightFrame=~0u;
unsigned frameNumber;
bool drawStateValid=false;
// Optional counters from the actual world draws, before any HUD compositing.
static FILE *renderAudit;
struct FrameAudit {unsigned perspective{},lit{},late{},character{},stop{};} frameAudit;
struct WorldPass {
    Nv2aSurface surface{};
    Nv2aRenderState depth{};
    unsigned frame=~0u;
    bool pending{};
} worldPass;
// Only an actual opaque map submission can arm these effects. A depth
// clear, menu model or stale camera on a reused render target cannot.
struct ArenaPass {
    const survival::Arena *arena{};
    bool electric=false;
    unsigned frame=~0u,color{},depth{};
    stage_camera::Snapshot camera{};
    float biasX{},biasY{};
    bool matches() const {
        return (arena || electric) && frame==frameNumber && color==worldPass.surface.color_va &&
               depth==worldPass.depth.zeta_va;
    }
} arenaPass;
struct Image
{
    bool enhanced = false, switchable = false, opaque = false;
    bool controllerArt=false, ps=false;
    unsigned lastUsed = 0;
    unsigned extraMip = 0;
    unsigned reflective = 0;
    UiSprite sprite = UiSprite::other;
    ComPtr<ID3D11ShaderResourceView> view, remapIcons;
    std::vector<uint8_t> raw;
    uint64_t staticGeneration{};
    std::array<uint8_t, 1024> palette{};
};
using ImageKey = std::tuple<unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned>;
std::map<ImageKey, Image> images;
struct Constants
{
    float viewport[4];
    unsigned control[4], finalColors[4], limits[4], stages[8][4], factors[8][4];
    float spriteOriginX, finishView[3];
    unsigned stageMaterial,sceneSilver,padding[2];
};
// A street alternates between a small number of complete shader configurations.
// Rebinding an existing constant buffer lets queued draws keep using it. Rewriting
// the same default buffer for each roadside material forces driver-side copies.
void bindDrawConstants(const Constants &data) {
    struct Slot { Constants contents{}; ComPtr<ID3D11Buffer> object; };
    static std::array<Slot,128> cache;
    unsigned hash=2166136261u;
    const auto *bytes=reinterpret_cast<const unsigned char*>(&data);
    const auto mix=[&](unsigned n){hash=(hash^n)*16777619u;};
    for(size_t i=0;i<offsetof(Constants,stages);i+=4) {
        unsigned n; std::memcpy(&n,bytes+i,4); mix(n);
    }
    mix(data.stageMaterial); mix(data.sceneSilver);
    if(data.control[0]){
        unsigned count=std::min(8u,data.control[0]&255u);
        for(unsigned i=0;i<count;++i) for(unsigned j=0;j<4;++j) {mix(data.stages[i][j]);mix(data.factors[i][j]);}
    }
    auto &slot=cache[(hash^(hash>>16))%cache.size()];
    if(!slot.object){
        D3D11_BUFFER_DESC d{}; d.ByteWidth=sizeof data; d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA initial{&data,0,0};
        if(SUCCEEDED(device->CreateBuffer(&d,&initial,&slot.object))) slot.contents=data;
    } else if(std::memcmp(&slot.contents,&data,sizeof data)){
        ctx->UpdateSubresource(slot.object.Get(),0,nullptr,&data,0,0);slot.contents=data;
    }
    auto *cb=slot.object ? slot.object.Get() : constants.Get();
    if(!slot.object) ctx->UpdateSubresource(cb,0,nullptr,&data,0,0);
    ctx->VSSetConstantBuffers(0,1,&cb);ctx->PSSetConstantBuffers(0,1,&cb);
}
template <class Desc, class Object> struct StateCache
{
    using Key = std::array<unsigned char, sizeof(Desc)>;
    std::map<Key, ComPtr<Object>> values;
    Key recent{};
    Object *recentState=nullptr;
    template <class Make> Object *get(const Desc &desc, Make make)
    {
        if (recentState && !memcmp(recent.data(),&desc,sizeof desc)) return recentState;
        Key key;
        memcpy(key.data(), &desc, sizeof(desc));
        auto entry=values.lower_bound(key);
        if (entry==values.end() || entry->first!=key) {
            entry=values.emplace_hint(entry,key,ComPtr<Object>{});
            const HRESULT hr=(device.Get()->*make)(&desc,entry->second.GetAddressOf());
            if (FAILED(hr)) fprintf(stderr,"[D3D11] Cannot create pipeline state (%08lx)\n",static_cast<unsigned long>(hr));
        }
        recent=key;recentState=entry->second.Get();
        return recentState;
    }
};
StateCache<D3D11_BLEND_DESC, ID3D11BlendState> blendStates;
StateCache<D3D11_DEPTH_STENCIL_DESC, ID3D11DepthStencilState> depthStates;
StateCache<D3D11_RASTERIZER_DESC, ID3D11RasterizerState> rasterStates;
StateCache<D3D11_SAMPLER_DESC, ID3D11SamplerState> samplers;
D3D11_TEXTURE2D_DESC textureDesc(unsigned w, unsigned h, DXGI_FORMAT format, unsigned bind)
{
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w;
    d.Height = h;
    d.Format = format;
    d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
    d.BindFlags = bind;
    return d;
}
bool fullFrame(const Nv2aSurface &s)
{
    return highDefinition && s.width == 640 && s.height == 480;
}
Target *target(const Nv2aSurface &s)
{
    if (!s.color_va || !s.width || !s.height || s.width > 4096 || s.height > 4096)
        return nullptr;
    auto &t = targets[s.color_va];
    if (!t.texture || t.width != s.width || t.height != s.height ||
        (fullFrame(s) && (t.hostWidth != outputWidth || t.hostHeight != outputHeight)))
    {
        t = Target{};
        t.hostWidth = fullFrame(s) ? outputWidth : s.width;
        t.hostHeight = fullFrame(s) ? outputHeight : s.height;
        if (s.width != t.hostWidth)
        {
            t.guestSampleX.resize(s.width);
            for (unsigned x = 0; x < s.width; ++x)
                t.guestSampleX[x] = (2 * x + 1) * t.hostWidth / (2 * s.width);
        }
        auto d = textureDesc(t.hostWidth, t.hostHeight, DXGI_FORMAT_B8G8R8A8_UNORM,
                             D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(device->CreateTexture2D(&d, nullptr, &t.texture)) ||
            FAILED(device->CreateRenderTargetView(t.texture.Get(), nullptr, &t.rtv)) ||
            FAILED(device->CreateShaderResourceView(t.texture.Get(), nullptr, &t.srv)))
            return nullptr;
        t.width = s.width;
        t.height = s.height;
    }
    t.pitch = s.pitch;
    return &t;
}
ID3D11DepthStencilView *depth(const Nv2aSurface &s, const Nv2aRenderState &r)
{
    unsigned w = fullFrame(s) ? outputWidth : s.width, h = fullFrame(s) ? outputHeight : s.height;
    auto &v = depths[{r.zeta_va, w, h}];
    if (!v.view) {
        auto d=textureDesc(w,h,DXGI_FORMAT_R24G8_TYPELESS,D3D11_BIND_DEPTH_STENCIL|D3D11_BIND_SHADER_RESOURCE);
        ComPtr<ID3D11Texture2D> t;
        D3D11_DEPTH_STENCIL_VIEW_DESC depthDesc{};
        depthDesc.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;
        depthDesc.ViewDimension=D3D11_DSV_DIMENSION_TEXTURE2D;
        if (SUCCEEDED(device->CreateTexture2D(&d,nullptr,&t)) &&
            SUCCEEDED(device->CreateDepthStencilView(t.Get(),&depthDesc,&v.view))) {
            D3D11_SHADER_RESOURCE_VIEW_DESC readDesc{};
            readDesc.Format=DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            readDesc.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;
            readDesc.Texture2D.MipLevels=1;
            device->CreateShaderResourceView(t.Get(),&readDesc,&v.sampled);
        }
        if (!v.view) {
            auto native=textureDesc(w,h,DXGI_FORMAT_D24_UNORM_S8_UINT,D3D11_BIND_DEPTH_STENCIL);
            t.Reset();
            if (SUCCEEDED(device->CreateTexture2D(&native,nullptr,&t)))
                device->CreateDepthStencilView(t.Get(),nullptr,&v.view);
        }
        if (v.view) ctx->ClearDepthStencilView(v.view.Get(),D3D11_CLEAR_DEPTH|D3D11_CLEAR_STENCIL,1,0);
    }
    return v.view.Get();
}
void unpack(uint32_t n, float *c)
{
    c[0] = ((n >> 16) & 255) / 255.f;
    c[1] = ((n >> 8) & 255) / 255.f;
    c[2] = (n & 255) / 255.f;
    c[3] = (n >> 24) / 255.f;
}
void flushTriangles();
void finishWorldPass();
void captureWorldImage(Target &rt,ID3D11ShaderResourceView *depthView,const VortexFootprint &vortex);
void antialiasWorld(Target &rt);
void applyStageEffects(Target &rt,ID3D11ShaderResourceView *worldDepth);
void clear(const Nv2aSurface *s, const Nv2aRenderState *r, uint32_t flags, uint32_t argb, uint32_t z)
{
    flushTriangles();
    drawStateValid=false;
    auto *t = target(*s);
    if (!t)
        return;
    if ((flags&1) && worldPass.pending && worldPass.frame==frameNumber &&
        worldPass.depth.zeta_va==r->zeta_va &&
        (arenaPass.matches() || stage_light_view(frameNumber,worldPass.surface.color_va)))
        { if (renderAudit) frameAudit.stop=1; finishWorldPass(); }
    if (finishedLightFrame!=frameNumber && (flags&1) && s->width==640 && s->height==480 && r->zeta_va &&
        (museum_world_visible() || crystal_lake_world_visible() || wardrobe_vortex_visible()))
        worldPass={*s,*r,frameNumber,true};
    if (flags & 0xf0)
    {
        float c[4];
        unpack(argb, c);
        ctx->ClearRenderTargetView(t->rtv.Get(), c);
        t->dirty = true;
    }
    if (flags & 3)
    {
        auto *v = depth(*s, *r);
        if (v)
            ctx->ClearDepthStencilView(v, (flags & 1 ? D3D11_CLEAR_DEPTH : 0) | (flags & 2 ? D3D11_CLEAR_STENCIL : 0),
                                       ((s->format >> 4) & 15) == 1 ? (z & 65535) / 65535.f : (z >> 8) / 16777215.f,
                                       (UINT8)z);
    }
}
D3D11_TEXTURE_ADDRESS_MODE address(unsigned a)
{
    switch (a)
    {
    case 1:
        return D3D11_TEXTURE_ADDRESS_WRAP;
    case 2:
        return D3D11_TEXTURE_ADDRESS_MIRROR;
    case 4:
        return D3D11_TEXTURE_ADDRESS_BORDER;
    default:
        return D3D11_TEXTURE_ADDRESS_CLAMP;
    }
}
ID3D11ShaderResourceView *image(const Nv2aTexture &t, unsigned &extraMip, unsigned &reflective, UiSprite &sprite, bool &opaque)
{
    auto rendered = targets.find(t.offset);
    if (rendered != targets.end())
        return rendered->second.srv.Get();
    if (!t.width || !t.height || t.width > 4096 || t.height > 4096)
        return nullptr;
    uint32_t bytes = 0;
    const uint8_t *pal = nullptr;
    const uint8_t *raw = nv2a_backend_texture_bytes(&t, &bytes, &pal);
    if (!raw)
        return nullptr;
    const unsigned baseBytes = bytes;
    const bool tiled = d3d8_format_is_swizzled(t.color) || d3d8_format_dxt_block_bytes(t.color);
    const unsigned levels = tiled ? std::min(13u, std::max(1u, t.levels)) : 1u;
    auto &im = images[{t.offset, t.width, t.height, t.color, t.pitch, t.palette, levels}];
    im.lastUsed = frameNumber;
    // Every byte in the cached span was range-checked when this layout was uploaded.
    const bool enhanced = recomp_enhanced_art() != 0;
    const auto epoch=stage_texture_epoch();
    const auto generation=im.staticGeneration==epoch ? epoch :
        (tiled ? stage_texture_generation(t.offset,std::max<size_t>(baseBytes,im.raw.size())) : 0);
    if (im.view && (!im.switchable || im.enhanced == enhanced) &&
        (!im.controllerArt || im.ps==(recomp_prompt_style()>=PAD_DS4)) &&
        ((generation && im.staticGeneration==generation) || !memcmp(raw, im.raw.data(), im.raw.size())) &&
        (!pal || !memcmp(pal, im.palette.data(), 1024)))
    {
        extraMip = im.extraMip;
        reflective = im.reflective;
        sprite = im.sprite;
        opaque = im.opaque;
        im.staticGeneration=generation;
        if (im.remapIcons && recomp_remap_icons_active()) {
            extraMip=2;
            return im.remapIcons.Get();
        }
        return im.view.Get();
    }
    const unsigned block = d3d8_format_dxt_block_bytes(t.color);
    DXGI_FORMAT fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
    const bool sedan = is_town_sedan_atlas(t);
    const bool paintSedan = enhanced && sedan;
    static const bool enhanceAsh = std::getenv("RECOMP_ORIGINAL_ASH") == nullptr;
    const auto *record = enhanceAsh && pal && t.width==t.height && t.color==0x0b
                       ? wardrobe_detail::bank().match(t.width,raw,baseBytes,pal) : nullptr;
    const char *ashMaterial = !record && enhanceAsh && pal && t.width == 128 && t.height == 128 && bytes == 16384
                            ? ash_textures::identify(raw, pal) : nullptr;
    if (t.color == 0x0c && !paintSedan) fmt = DXGI_FORMAT_BC1_UNORM;
    if (t.color == 0x0e) fmt = DXGI_FORMAT_BC2_UNORM;
    if (t.color == 0x0f) fmt = DXGI_FORMAT_BC3_UNORM;

    Nv2aTexture mip = t;
    std::array<D3D11_SUBRESOURCE_DATA, 13> sub{};
    std::array<std::vector<uint32_t>, 13> decoded;
    unsigned used = 0, span = 0;
    for (unsigned level = 0; level < levels; ++level)
    {
        const uint8_t *mipPalette = nullptr;
        const uint8_t *data = level ? nv2a_backend_texture_bytes(&mip, &bytes, &mipPalette) : raw;
        if (!data) break;
        if (fmt != DXGI_FORMAT_B8G8R8A8_UNORM)
            sub[level] = {data, ((mip.width + 3) / 4) * block, 0};
        else if (t.color == 0x12)
            sub[level] = {data, mip.pitch, 0};
        else
        {
            decoded[level].resize((size_t)mip.width * mip.height);
            if (!nv2a_backend_decode_texture(&mip, decoded[level].data())) break;
            sub[level] = {decoded[level].data(), mip.width * 4, 0};
        }
        ++used;
        span += bytes;
        if (mip.width == 1 && mip.height == 1) break;
        if (mip.offset > UINT32_MAX - bytes) break;
        mip.offset += bytes;
        mip.width = std::max(1u, mip.width / 2);
        mip.height = std::max(1u, mip.height / 2);
    }
    if (!used) return nullptr;
    if (paintSedan) {
        uint32_t *pixels[13]{};
        for (unsigned i = 0; i < used; ++i) pixels[i] = decoded[i].data();
        paint_town_sedan_roof(pixels, used);
    }
    const auto *detail=enhanced && record ? wardrobe_detail::bank().get(record->slot) : nullptr;
    bool switchable = sedan || record || ashMaterial;
    auto d = textureDesc(t.width, t.height, fmt, D3D11_BIND_SHADER_RESOURCE);
    std::vector<uint32_t> magnified;
    if (detail) {
        d.Width=d.Height=detail->size;
        d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        used=1;
        sub[0]={detail->pixels.data(),d.Width*4,0};
        for (const auto &mipPixels:detail->mips) {
            sub[used]={mipPixels.data(),(d.Width>>used)*4,0};
            ++used;
        }
    } else if (enhanced && ashMaterial && !decoded[0].empty() && used < sub.size()) {
        magnified = ash_textures::magnify(decoded[0].data());
        std::move_backward(sub.begin(), sub.begin()+used, sub.begin()+used+1);
        d.Width = d.Height = 256;
        sub[0] = {magnified.data(), d.Width*4, 0};
        ++used;
    }
#ifdef HAVE_BOSS_DISC_ART
    const bool jason = fmt == DXGI_FORMAT_BC1_UNORM && t.width == 2048 && t.height == 2048 &&
        baseBytes == 2097152 && !memcmp(raw,jasonArtSamples,16) &&
        !memcmp(raw+baseBytes/2,jasonArtSamples+16,16) && !memcmp(raw+baseBytes-16,jasonArtSamples+32,16);
    switchable |= jason;
    if (jason && !enhanced) {
        d.Width = d.Height = 256;
        used = 7;
        size_t offset = 0;
        for (unsigned i=0; i<used; ++i) {
            const unsigned side=256u >> i, pitch=side*2;
            sub[i]={jasonDiscArt+offset,pitch,0};
            offset += pitch*(side/4);
        }
    }
#endif
    d.MipLevels = used;
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(device->CreateTexture2D(&d, sub.data(), &tex)) ||
        FAILED(device->CreateShaderResourceView(tex.Get(), nullptr, &view)))
        return nullptr;
    reflective = sedan ? 1u : 0u;
    if (pal && t.width==64 && t.height==64 && !memcmp(pal,"\x35\x2a\x21\xff\x59\x4a\x3d\xff",8)) reflective=2;
    auto fingerprint=[](const uint8_t *data,unsigned count) {
        uint32_t hash=2166136261u;
        for (unsigned n=0;n<count;++n) hash=(hash^data[n])*16777619u;
        return hash;
    };
    if (pal && t.width==512 && t.height==512 && fingerprint(pal,1024)==0xc1ec25f6u) reflective=3;
    // Reserved palette entries identify silver, gold and black leather.
    if (pal && t.width==t.height && (t.width==128 || t.width==256 || t.width==512)) {
        const uint8_t *marker=pal+254*4;
        if (!memcmp(marker+1,"\x43\x47\xff\x4e\x48\x53\xff",7) &&
            (t.width==512 ? (marker[0]==9 || marker[0]==6) : marker[0]>=5 && marker[0]<=8))
            reflective=marker[0];
    }
    // The varnished plank texture under the Downtown church pews.
    if (t.color==0x0c && t.width==128 && t.height==128 && span>=256 &&
        fingerprint(raw,256)==0x11d2976bu) reflective=4;
    im.reflective = reflective;
    extraMip = 0;
    im.remapIcons.Reset();
    im.controllerArt=false;
    if (detail) {
        for (unsigned n=detail->size;n>t.width;n/=2) ++extraMip;
        fprintf(stderr,"[D3D11] Wardrobe slot %u: %u -> %u, finish %u\n",record->slot,t.width,detail->size,reflective);
    } else if (!magnified.empty()) {
        extraMip = 1;
        fprintf(stderr, "[D3D11] Ash %s texture 128x128 -> 256x256\n", ashMaterial);
    } else {
        im.ps=recomp_prompt_style()>=PAD_DS4;
        extraMip = upscale_game_texture(device.Get(),ctx.Get(),t.width,t.height,t.color,used,raw,baseBytes,pal,enhanced,switchable,sprite,view,im.remapIcons,im.ps,im.controllerArt);
    }
    im.switchable = switchable;
    im.enhanced = enhanced;
    im.view = view;
    im.extraMip = extraMip;
    im.sprite = sprite;
    opaque = im.opaque = opaque_shadow_texture(d.Format,d.Width,d.Height,sub[0]);
    im.raw.assign(raw, raw + span);
    im.staticGeneration=tiled ? stage_texture_generation(t.offset,span) : 0;
    if (pal)
        memcpy(im.palette.data(), pal, 1024);
    if (im.remapIcons && recomp_remap_icons_active()) {
        extraMip=2;
        return im.remapIcons.Get();
    }
    return view.Get();
}
D3D11_BLEND factor(unsigned f, bool alpha)
{
    switch (f)
    {
    case 0:
        return D3D11_BLEND_ZERO;
    case 1:
        return D3D11_BLEND_ONE;
    case 0x300:
        return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x301:
        return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x302:
        return D3D11_BLEND_SRC_ALPHA;
    case 0x303:
        return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x304:
        return D3D11_BLEND_DEST_ALPHA;
    case 0x305:
        return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x306:
        return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x307:
        return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x308:
        return alpha ? D3D11_BLEND_ONE : D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001:
    case 0x8003:
        return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002:
    case 0x8004:
        return D3D11_BLEND_INV_BLEND_FACTOR;
    default:
        return D3D11_BLEND_ONE;
    }
}
D3D11_COMPARISON_FUNC compare(unsigned v)
{
    return v >= 0x200 && v <= 0x207 ? (D3D11_COMPARISON_FUNC)(v - 0x200 + 1) : D3D11_COMPARISON_ALWAYS;
}
D3D11_STENCIL_OP stencilOp(unsigned v)
{
    switch (v)
    {
    case 0:
        return D3D11_STENCIL_OP_ZERO;
    case 0x1e01:
        return D3D11_STENCIL_OP_REPLACE;
    case 0x1e02:
        return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1e03:
        return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150a:
        return D3D11_STENCIL_OP_INVERT;
    case 0x8507:
        return D3D11_STENCIL_OP_INCR;
    case 0x8508:
        return D3D11_STENCIL_OP_DECR;
    default:
        return D3D11_STENCIL_OP_KEEP;
    }
}
void pipeline(const Nv2aRenderState &r, bool clipDepth = false, bool secondTarget = false, bool writeInk = false)
{
    D3D11_BLEND_DESC b = {};
    auto &t = b.RenderTarget[0];
    if(secondTarget){
        b.IndependentBlendEnable=TRUE;
        for(unsigned i=1;i<8;++i){
            auto &mask=b.RenderTarget[i];
            mask.SrcBlend=mask.SrcBlendAlpha=D3D11_BLEND_ONE;
            mask.DestBlend=mask.DestBlendAlpha=D3D11_BLEND_ZERO;
            mask.BlendOp=mask.BlendOpAlpha=D3D11_BLEND_OP_ADD;
        }
        b.RenderTarget[1].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED;
        if (writeInk) {
            // Record the premultiplied color and coverage of the native
            // strokes, including black drop shadows and layered script fades.
            auto &ink=b.RenderTarget[1];
            ink.BlendEnable=TRUE;
            ink.SrcBlend=D3D11_BLEND_SRC_ALPHA; ink.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
            ink.SrcBlendAlpha=D3D11_BLEND_ONE; ink.DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA;
            ink.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
        }
    }
    t.BlendEnable = r.blend_enable != 0;
    t.SrcBlend = factor(r.blend_src, false);
    t.DestBlend = factor(r.blend_dst, false);
    t.SrcBlendAlpha = factor(r.blend_src, true);
    t.DestBlendAlpha = factor(r.blend_dst, true);
    t.BlendOp = t.BlendOpAlpha = r.blend_eq == 0x800a   ? D3D11_BLEND_OP_SUBTRACT
                                 : r.blend_eq == 0x800b ? D3D11_BLEND_OP_REV_SUBTRACT
                                 : r.blend_eq == 0x8007 ? D3D11_BLEND_OP_MIN
                                 : r.blend_eq == 0x8008 ? D3D11_BLEND_OP_MAX
                                                        : D3D11_BLEND_OP_ADD;
    t.RenderTargetWriteMask =
        ((r.color_mask >> 16) & 1) | ((r.color_mask >> 7) & 2) | ((r.color_mask & 1) << 2) | ((r.color_mask >> 21) & 8);
    float color[4];
    unpack(r.blend_color, color);
    ctx->OMSetBlendState(blendStates.get(b, &ID3D11Device::CreateBlendState), color, ~0u);
    D3D11_DEPTH_STENCIL_DESC d = {};
    d.DepthEnable = r.depth_test_enable || r.depth_write;
    d.DepthWriteMask = r.depth_write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = r.depth_test_enable ? compare(r.depth_func) : D3D11_COMPARISON_ALWAYS;
    d.StencilEnable = r.stencil_enable != 0;
    d.StencilReadMask = (UINT8)r.stencil_func_mask;
    d.StencilWriteMask = (UINT8)r.stencil_write_mask;
    d.FrontFace = {stencilOp(r.stencil_fail), stencilOp(r.stencil_zfail), stencilOp(r.stencil_zpass),
                   compare(r.stencil_func)};
    d.BackFace = d.FrontFace;
    ctx->OMSetDepthStencilState(depthStates.get(d, &ID3D11Device::CreateDepthStencilState), r.stencil_ref);
    D3D11_RASTERIZER_DESC rs = {};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.DepthClipEnable = clipDepth;
    rs.CullMode = !r.cull_enable ? D3D11_CULL_NONE : r.cull_face == 0x404 ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
    rs.FrontCounterClockwise = r.front_face == 0x901;
    ctx->RSSetState(rasterStates.get(rs, &ID3D11Device::CreateRasterizerState));
}
ComPtr<ID3D11ShaderResourceView> white;
bool ensureVertices(unsigned n)
{
    if (vertices && n <= vertexCapacity)
        return true;
    D3D11_BUFFER_DESC d = {};
    d.ByteWidth = std::max(32768u, n) * (unsigned)sizeof(Nv2aVertex);
    d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    vertices.Reset();
    vertexCapacity = 0;
    vertexCursor = 0;
    if (FAILED(device->CreateBuffer(&d, nullptr, &vertices)))
        return false;
    vertexCapacity = d.ByteWidth / sizeof(Nv2aVertex);
    return true;
}
ID3D11PixelShader *materialShader(const Constants &c)
{
    if (!c.limits[1]) return ps.Get();
    const auto &s = c.stages[0];
    switch (boomstick::material(c.control[0], c.control[1], c.control[2], c.control[3], s[0], s[1], s[2], s[3])) {
        case boomstick::Material::solid: return c.limits[3] ? ps.Get() : solidMaterial.Get();
        case boomstick::Material::vertex: return vertexMaterial.Get();
        case boomstick::Material::constant: return constantMaterial.Get();
        case boomstick::Material::resolve: return resolve.Get();
        default: return ps.Get();
    }
}
// The title submits particle clouds one quad at a time. Preserve primitive
// order while sharing one host draw for consecutive identical pipeline states.
enum class Viewport { full, center, left, right };
struct DrawKey
{
    ID3D11RenderTargetView *surface;
    ID3D11RenderTargetView *mask;
    ID3D11DepthStencilView *depth;
    ID3D11PixelShader *shader;
    ID3D11ShaderResourceView *views[4];
    ID3D11SamplerState *samplers[4];
    Constants constants;
    Nv2aRenderState state;
};
DrawKey activeDraw{};
std::vector<Nv2aVertex> queuedVertices;

void flushTriangles()
{
    if (queuedVertices.empty())
        return;
    UINT count = static_cast<UINT>(queuedVertices.size());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (ensureVertices(count))
    {
        // Draws issued since the last discard still own the preceding range.
        // Append new vertices until the allocation needs to wrap.
        if (count > vertexCapacity - vertexCursor)
            vertexCursor = 0;
        auto mode = vertexCursor ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
        if (SUCCEEDED(ctx->Map(vertices.Get(), 0, mode, 0, &mapped)))
        {
            memcpy(static_cast<Nv2aVertex *>(mapped.pData) + vertexCursor, queuedVertices.data(),
                   count * sizeof(Nv2aVertex));
            ctx->Unmap(vertices.Get(), 0);
            ID3D11Buffer *buffer = vertices.Get();
            UINT stride = sizeof(Nv2aVertex), offset = 0;
            ctx->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
            ctx->Draw(count, vertexCursor);
            vertexCursor += count;
        }
    }
    queuedVertices.clear();
}
// Reject an entire batch only when all vertices lie beyond the same edge.
bool whollyOutside(const Nv2aSurface &surface, const Nv2aBatch &batch)
{
    // A right-aligned line can extend beyond the old guest viewport. Its
    // vertices are valid throughout the wider host canvas.
    float gutter = 0;
    if (fullFrame(surface) && outputWidth*9 > outputHeight*16 &&
        batch.vertices[0].z == 0.f && batch.vertices[0].rhw == 1.f)
        gutter = .5f*surface.width*(float(outputWidth)*9/(outputHeight*16)-1.f);
    unsigned common = 15;
    for (unsigned i = 0; i < batch.count && common; ++i)
    {
        const auto &v = batch.vertices[i];
        unsigned outside = (v.x < -1.f-gutter) | ((v.y < -1.f) << 1) | ((v.x > surface.width + 1.f+gutter) << 2) |
                           ((v.y > surface.height + 1.f) << 3);
        common &= outside;
    }
    return common != 0;
}
// The original HUD uses a height-scaled 16:9 canvas. Keep the native size
// of its artwork and move only the groups that belong at a screen edge.
Viewport spriteViewport(const Nv2aSurface &s, const Nv2aBatch &b, UiSprite sprite)
{
    if (!fullFrame(s) || outputWidth*9 <= outputHeight*16 || b.vertices[0].z != 0.f || sprite == UiSprite::fog)
        return Viewport::full;
    // FE_GALRY draws its frame in four independent quarters. They all
    // belong to the same full canvas as the slide, even on an ultrawide.
    static unsigned galleryFrame=~0u;
    if (sprite == UiSprite::galleryFrame) {
        galleryFrame=frameNumber;
        return Viewport::full;
    }
    if (sprite == UiSprite::galleryLogo) return Viewport::left;
    float left = float(s.width), right = 0;
    for (unsigned i=0; i<b.count; ++i) {
        const auto &v = b.vertices[i];
        if (v.rhw != 1.f || v.z != 0.f) return Viewport::full;
        left = std::min(left,v.x);
        right = std::max(right,v.x);
    }
    if (left <= 1.f && right >= s.width-1.f) return Viewport::full;
    // The Back caption already uses the right safe edge. Follow it with
    // its translucent backing, leaving the glyphs and page counter alone.
    if (galleryFrame==frameNumber && sprite==UiSprite::other &&
        left>s.width*.5f && right-left>s.width*.2f && b.vertices[0].y>s.height*.8f)
        return Viewport::right;
    if (sprite == UiSprite::hud) {
        if (right < s.width*.5f) return Viewport::left;
        if (left > s.width*.5f) return Viewport::right;
    }
    return Viewport::center;
}

void spreadFog(Nv2aVertex *vertices, unsigned count, float canvasWidth, float aspectScale)
{
    // Each cloud is one native quad. Keep its width in pixels while spreading
    // the particle centers between the two edges of the larger canvas.
    float left = vertices[0].x, right = left;
    for (unsigned i=1; i<count; ++i) {
        left = std::min(left,vertices[i].x);
        right = std::max(right,vertices[i].x);
    }
    const float width = right-left;
    if (width >= canvasWidth) return;
    const float center = (left+right)*.5f;
    const float travel = (canvasWidth-width*aspectScale)/(canvasWidth-width);
    const float wideCenter = canvasWidth*.5f+(center-canvasWidth*.5f)*travel;
    for (unsigned i=0; i<count; ++i)
        vertices[i].x = wideCenter+(vertices[i].x-center)*aspectScale;
}
ID3D11RenderTargetView *glyphLayer(Target &rt) {
    if (!rt.inkTarget) {
        auto d=textureDesc(rt.hostWidth,rt.hostHeight,DXGI_FORMAT_B8G8R8A8_UNORM,
                           D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> view;
        ComPtr<ID3D11RenderTargetView> target;
        if(FAILED(device->CreateTexture2D(&d,nullptr,&tex)) || FAILED(device->CreateShaderResourceView(tex.Get(),nullptr,&view)) ||
           FAILED(device->CreateRenderTargetView(tex.Get(),nullptr,&target))) return nullptr;
        rt.ink=std::move(tex);rt.inkView=std::move(view);rt.inkTarget=std::move(target);
    }
    if(rt.inkFrame!=frameNumber) {
        const float clear[4]={};ctx->ClearRenderTargetView(rt.inkTarget.Get(),clear);
        rt.inkFrame=frameNumber;
    }
    return rt.inkTarget.Get();
}
void draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    auto *rt = target(*s);
    if (!rt || !b->count || whollyOutside(*s, *b))
        return;
    const auto &r = *b->state;
    if (r.cull_enable && r.cull_face == 0x408)
        return;
    Constants c = {};
    c.viewport[0] = 2.f / s->width;
    c.viewport[1] = 2.f / s->height;
    c.viewport[2] = ((s->format >> 4) & 15) == 1 ? 1.f / 65535 : 1.f / 16777215;
    c.finalColors[2] = b->fog_color;
    c.finalColors[3] = r.alpha_test_enable ? r.alpha_func : 0;
    c.limits[0] = r.alpha_ref & 255;
    c.limits[2] = b->texture != nullptr;
    if (b->combiner)
    {
        auto &rc = *b->combiner;
        c.limits[1] = 1;
        c.control[0] = rc.control;
        c.control[1] = rc.stage_program;
        c.control[2] = rc.final0;
        c.control[3] = rc.final1;
        c.finalColors[0] = rc.final_c0;
        c.finalColors[1] = rc.final_c1;
        for (unsigned i = 0; i < (rc.control & 255) && i < 8; ++i)
        {
            c.stages[i][0] = rc.color_icw[i];
            c.stages[i][1] = rc.alpha_icw[i];
            c.stages[i][2] = rc.color_ocw[i];
            c.stages[i][3] = rc.alpha_ocw[i];
            c.factors[i][0] = rc.factor0[i];
            c.factors[i][1] = rc.factor1[i];
        }
    }
    else
        c.control[1] = b->texture ? 1 : 0;
    if (s->width == 640 && s->height == 480 && r.depth_test_enable && r.depth_write && c.control[1] == 1)
    {
        static unsigned sampledFrame = ~0u;
        static float fill;
        if (sampledFrame != frameNumber)
        {
            fill = town_studio_fill();
            sampledFrame = frameNumber;
        }
        c.viewport[3] = fill;
    }
    ID3D11ShaderResourceView *views[4] = {};
    ID3D11SamplerState *states[4] = {};
    const unsigned filtering = recomp_texture_filtering();
    UiSprite sprite = UiSprite::other;
    bool opaqueBase=false;
    // Warm the surroundings on the first world draw. Otherwise a reflective
    // surface entering the view switches finishes one frame after it appears.
    const bool reflectiveView=s->width==640 && s->height==480 && r.zeta_va && r.depth_test_enable &&
                              r.depth_write && b->vertices[0].rhw!=1.f && recomp_debug_reflections() &&
                              reflections.prepare(device.Get(),ctx.Get(),frameNumber,rt->hostWidth,rt->hostHeight);
    for (unsigned i = 0; i < 4; ++i)
    {
        if (!((c.control[1] >> (5 * i)) & 31))
            continue;
        const auto *t = b->stages[i];
        unsigned extraMip = 0;
        unsigned material = 0;
        UiSprite stageSprite = UiSprite::other;
        bool opaque=false;
        views[i] = t ? image(*t, extraMip, material, stageSprite, opaque) : nullptr;
        if (i==0) opaqueBase=opaque;
        if (i == 0) sprite = stageSprite;
        if (i==0 && sprite==UiSprite::autumnLeaf && crystal_lake_world_visible()) return;
        if (i==0 && material && r.depth_test_enable && r.depth_write && recomp_debug_reflections()) {
            if (material>=5) {
                // Costume finishes can draw before the scene capture, including story cameras.
                c.limits[3]=material;
                c.finishView[0]=2.f/rt->hostWidth;
                c.finishView[1]=2.f/rt->hostHeight;
                c.finishView[2]=float(rt->hostWidth)/rt->hostHeight;
            }
            if (material<=5 && reflectiveView) {
                c.limits[3]=material;
                c.sceneSilver=material==5;
            }
        }
        if (!views[i])
            views[i] = white.Get();
        D3D11_SAMPLER_DESC samp = {};
        samp.MaxAnisotropy = 1;
        samp.AddressU = t ? address(t->addr_u) : D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.AddressV = t ? address(t->addr_v) : D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        unsigned minf = t ? (t->filter >> 16) & 255 : 0, mag = t ? (t->filter >> 24) & 15 : 0;
        const bool minLinear = extraMip >= 2 || minf == 2 || minf == 4 || minf == 6;
        const bool useMips = minf >= 3 && minf <= 6;
        samp.Filter = D3D11_ENCODE_BASIC_FILTER(minLinear ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                                                (extraMip >= 2 || mag == 2) ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                                                minf >= 5 ? D3D11_FILTER_TYPE_LINEAR : D3D11_FILTER_TYPE_POINT,
                                                D3D11_FILTER_REDUCTION_TYPE_STANDARD);
        // A floor viewed edge-on can span many texels along its depth while
        // still showing individual boards across its width. Keep the guest's
        // mip range and bias, but sample that directional footprint.
        if (filtering > 1 && r.depth_test_enable && r.depth_write && b->vertices[0].rhw != 1.f &&
            minLinear && mag == 2 && t && stageSprite == UiSprite::other &&
            (d3d8_format_is_swizzled(t->color) || d3d8_format_dxt_block_bytes(t->color))) {
            samp.Filter = D3D11_FILTER_ANISOTROPIC;
            samp.MaxAnisotropy = filtering;
        }
        if (useMips && t)
        {
            samp.MinLOD = ((t->control >> 18) & 0xfff) / 256.0f;
            samp.MaxLOD = std::max(samp.MinLOD, ((t->control >> 6) & 0xfff) / 256.0f);
            if (extraMip) {
                if (samp.MinLOD > 0) samp.MinLOD += float(extraMip);
                samp.MaxLOD += float(extraMip);
            }
            const int bias = (int(t->filter & 0x1fff) ^ 0x1000) - 0x1000;
            samp.MipLODBias = std::min(15.99f, std::max(-16.0f, bias / 256.0f));
        }
        samp.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
        states[i] = samplers.get(samp, &ID3D11Device::CreateSamplerState);
    }
    const bool overlay=(sprite==UiSprite::hud || sprite==UiSprite::lettering || sprite==UiSprite::overlay) &&
                       std::all_of(b->vertices,b->vertices+b->count,[](const Nv2aVertex &v){
                           return v.rhw==1.f && v.z==0.f;
                       });
    // Cinematics and location cards can submit lettering before (or instead
    // of) a health bar. Capture and light only the world behind that ink.
    if (worldPass.pending && s->color_va==worldPass.surface.color_va &&
        overlay)
        { if (renderAudit) frameAudit.stop=2; finishWorldPass(); }
    auto *shader = materialShader(c);
    const bool useConstant = shader == constantMaterial.Get();
    const bool bakeColor = useConstant || shader == solidMaterial.Get();
    unsigned diffuse = c.factors[0][0];
    if (shader != ps.Get())
    {
        // Only the viewport and alpha test remain uniforms for these shaders.
        if (useConstant)
            shader = vertexMaterial.Get();
        Constants material{};
        memcpy(material.viewport, c.viewport, sizeof c.viewport);
        material.finalColors[3] = c.finalColors[3];
        material.limits[0] = c.limits[0];
        material.limits[3] = c.limits[3];
        material.sceneSilver = c.sceneSilver;
        memcpy(material.finishView,c.finishView,sizeof c.finishView);
        c = material;
    }
    if (renderAudit && r.depth_test_enable && b->vertices[0].rhw!=1.f && s->width==640 && s->height==480) {
        ++frameAudit.perspective;
        if (finishedLightFrame==frameNumber) ++frameAudit.late;
    }
    if (finishedLightFrame!=frameNumber && stageCombiner && s->width==640 && s->height==480 && r.zeta_va && r.depth_test_enable &&
        b->vertices[0].rhw!=1.f && b->texture && sprite==UiSprite::other && shader!=solidMaterial.Get()) {
        c.stageMaterial=stage_light_material(device.Get(),ctx.Get(),*s,*b->texture,frameNumber,
                                                  rt->hostWidth,rt->hostHeight,r.depth_write!=0,b->position_stream);
        if (r.depth_write && stage_shadow_caster(frameNumber,s->color_va,b->texture->offset,c.stageMaterial))
            stageShadows.collect(frameNumber,*s,*b,views[0],states[0],opaqueBase);
        if (c.stageMaterial) {
            if (renderAudit) {++frameAudit.lit; frameAudit.character+=c.stageMaterial==10;}
            worldPass={*s,r,frameNumber,true};
            shader=shader==ps.Get() ? stageCombiner.Get() :
                   shader==resolve.Get() ? stageResolve.Get() : stageVertex.Get();
        }
    }
    DrawKey key{};
    const auto viewport = spriteViewport(*s,*b,sprite);
    if (viewport != Viewport::full) {
        // Use the whole raster for clipping. A line placed by the frontend
        // can cross the old 16:9 edge without losing individual letters.
        const float scale = outputHeight*(16.f/9.f)/outputWidth;
        c.viewport[0] *= scale;
        if (viewport == Viewport::center) c.spriteOriginX = 1.f-scale;
        if (viewport == Viewport::right) c.spriteOriginX = 2.f*(1.f-scale);
    }
    key.surface = rt->rtv.Get();
    if(c.stageMaterial && r.depth_write && (c.stageMaterial==10 || rt->maskFrame==frameNumber)){
        if(!rt->actorTarget){
            auto d=textureDesc(rt->hostWidth,rt->hostHeight,DXGI_FORMAT_R8_UNORM,
                               D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
            ComPtr<ID3D11Texture2D> mask;
            if(SUCCEEDED(device->CreateTexture2D(&d,nullptr,&mask)) &&
               SUCCEEDED(device->CreateShaderResourceView(mask.Get(),nullptr,&rt->actorView)))
                device->CreateRenderTargetView(mask.Get(),nullptr,&rt->actorTarget);
        }
        if(rt->actorTarget && rt->maskFrame!=frameNumber){
            const float zero[4]={};ctx->ClearRenderTargetView(rt->actorTarget.Get(),zero);rt->maskFrame=frameNumber;
        }
        key.mask=rt->actorTarget.Get();
    }
    const bool screenText=overlay && sprite==UiSprite::lettering && !r.stencil_enable;
    // A projected character or a depth clear must never punch holes in a
    // screen-space location card. Retain the game's texture and text opacity.
    key.state=r;
    if(screenText) key.state.depth_test_enable=key.state.depth_write=0;
    key.depth = screenText ? nullptr : depth(*s,r);
    if(screenText && screenGlyph && shader==vertexMaterial.Get() &&
       r.blend_enable && r.blend_eq==0x8006 && r.blend_src==0x302 && r.blend_dst==0x303 &&
       worldPass.frame==frameNumber && worldPass.surface.color_va==s->color_va && !worldPass.pending &&
       recomp_debug_frame_rate()>60) {
        if((key.mask=glyphLayer(*rt))) shader=screenGlyph.Get();
    }
    key.shader = shader;
    memcpy(key.views, views, sizeof views);
    memcpy(key.samplers, states, sizeof states);
    key.constants = c;
    if (!queuedVertices.empty() && (queuedVertices.size() + b->count > 65536 || memcmp(&key, &activeDraw, sizeof key)))
        flushTriangles();
    if (queuedVertices.empty())
    {
        const bool reset=!drawStateValid;
        const bool targetChange=reset || key.surface!=activeDraw.surface ||
                                key.mask!=activeDraw.mask || key.depth!=activeDraw.depth;
        if (targetChange) {
            ID3D11RenderTargetView *destinations[]={key.surface,key.mask};
            ctx->OMSetRenderTargets(key.mask?2:1, destinations, key.depth);
            D3D11_VIEWPORT vp={0,0,(float)rt->hostWidth,(float)rt->hostHeight,0,1};
            ctx->RSSetViewports(1,&vp);
        }
        if (reset || shader!=activeDraw.shader) ctx->PSSetShader(shader,nullptr,0);
        if (c.stageMaterial && (reset || !activeDraw.constants.stageMaterial)) bind_stage_lights(ctx.Get());
        if (c.sceneSilver || (c.limits[3] && c.limits[3]<=4))
            reflections.bind(ctx.Get());
        if (targetChange || memcmp(views,activeDraw.views,sizeof views)) ctx->PSSetShaderResources(0,4,views);
        if (reset || memcmp(states,activeDraw.samplers,sizeof states)) ctx->PSSetSamplers(0,4,states);
        if (reset || memcmp(&c,&activeDraw.constants,sizeof c)) bindDrawConstants(c);
        if (reset || key.mask!=activeDraw.mask || memcmp(&key.state,&activeDraw.state,sizeof key.state))
            pipeline(key.state,false,key.mask!=nullptr,shader==screenGlyph.Get());
        activeDraw=key; drawStateValid=true;
    }
    size_t first = queuedVertices.size();
    queuedVertices.insert(queuedVertices.end(), b->vertices, b->vertices + b->count);
    if (sprite == UiSprite::fog && fullFrame(*s) && outputWidth*9 > outputHeight*16 && b->count == 6)
        spreadFog(queuedVertices.data()+first,b->count,float(s->width),outputHeight*(16.f/9.f)/outputWidth);
    if (bakeColor)
        for (size_t i = first; i < queuedVertices.size(); ++i)
            queuedVertices[i].diffuse = diffuse;
    rt->dirty = true;
}
void drawSwordLightning(const Nv2aSurface &surface,const stage_camera::Snapshot &camera,float bx,float by) {
    const auto &v=camera.view,&p=camera.projection;
    if (!(p[0]>1 && p[5]<-1 && p[11]==1 && p[14]>0)) return;
    const float sx=2.f*surface.aa_sx*p[0]/surface.width;
    const float sy=-2.f*surface.aa_sy*p[5]/surface.height;
    const float range=((surface.format>>4)&15)==1 ? 65535.f : 16777215.f;
    auto project=[&](const lightning::Point &point,float offset) {
        float eye[3];
        for (unsigned j=0;j<3;++j)
            eye[j]=v[12+j]+point[0]*v[j]+point[1]*v[4+j]+point[2]*v[8+j];
        // Pull the ribbon just in front of the metal. For the burst, put
        // its depth on the near side of the victim instead of inside it.
        float z=eye[2], depth=1.f-p[10]/range-p[14]/(range*std::max(.1f,z-offset));
        return lightning::Clip{eye[0]*sx+bx*z,eye[1]*sy+by*z,z*depth,z};
    };
    const auto &fx=lightning::current();
    if (fx.attached)
        lightning::draw(device.Get(),ctx.Get(),sy/sx,project(fx.blade.guard,.37f),
                        project(fx.blade.middle,.23f),project(fx.blade.tip,.16f));
    const auto now=lightning::millis();
    for (const auto &spark:fx.sparks) {
        if (!spark.start || now-spark.start>=260) continue;
        float age=float(now-spark.start)/260.f, radius=3.8f+age*2.7f;
        lightning::draw(device.Get(),ctx.Get(),sy/sx,project(spark.center,2.7f),
                        {sx*radius,sy*radius,0,0},{},1.f-age);
    }
}
void finishWorldPass() {
    if (!worldPass.pending) return;
    worldPass.pending=false;
    const bool lake=crystal_lake_world_visible();
    const bool portal=wardrobe_vortex_visible();
    const bool liveView=arenaPass.matches() && arenaPass.camera.generation==stage_texture_epoch() &&
                        recomp_player_view_visible();
    const auto *arena=liveView && arenaPass.arena==survival::activeArena() ? arenaPass.arena : nullptr;
    const bool electric=liveView && arenaPass.electric && lightning::equipped();
    arenaPass.arena=nullptr;
    arenaPass.electric=false;
    VortexFootprint vortex{};
    const bool museum=museum_world_visible();
    auto *rt=target(worldPass.surface);
    if (!rt || !worldPass.depth.zeta_va) return;
    // Native characters and added scenery share the same depth attachment.
    flushTriangles();
    drawStateValid=false;
    Nv2aRenderState state=worldPass.depth;
    state.depth_test_enable=state.depth_write=1;
    state.depth_func=0x203; // LEQUAL for opaque scenery.
    state.color_mask=0x01010101;
    state.cull_enable=state.blend_enable=state.alpha_test_enable=state.stencil_enable=0;
    auto *dsv=depth(worldPass.surface,state);
    if (!dsv) return;
    auto bindWorld=[&]() {
        ctx->OMSetRenderTargets(1,rt->rtv.GetAddressOf(),dsv);
        D3D11_VIEWPORT vp={0,0,float(rt->hostWidth),float(rt->hostHeight),0,1};
        ctx->RSSetViewports(1,&vp);
        pipeline(state,true);
    };
    if (lake || portal || museum) {
        bindWorld();
        D3D11_SAMPLER_DESC samp{};
        samp.MaxAnisotropy=std::max(1u,std::min(16u,recomp_texture_filtering()));
        samp.Filter=samp.MaxAnisotropy>1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        samp.AddressU=samp.AddressV=samp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
        samp.ComparisonFunc=D3D11_COMPARISON_ALWAYS; samp.MaxLOD=7;
        auto *sampler=samplers.get(samp,&ID3D11Device::CreateSamplerState);
        ctx->PSSetSamplers(0,1,&sampler);
        if (lake) draw_crystal_lake(device.Get(),ctx.Get(),worldPass.surface,frameNumber);
        else if (portal) draw_wardrobe_vortex(device.Get(),ctx.Get(),worldPass.surface,vortex);
        else {
            const bool probe=recomp_debug_reflections() &&
                reflections.prepare(device.Get(),ctx.Get(),frameNumber,rt->hostWidth,rt->hostHeight);
            if (probe) reflections.bind(ctx.Get());
            draw_museum_gallery(device.Get(),ctx.Get(),worldPass.surface,frameNumber,probe);
        }
        ctx->VSSetShader(vs.Get(),nullptr,0);
        ctx->IASetInputLayout(layout.Get());
    }
    if ((lake || museum) && !stage_light_view(frameNumber,worldPass.surface.color_va))
        prepare_custom_stage_light_view(device.Get(),ctx.Get(),worldPass.surface,frameNumber,rt->hostWidth,rt->hostHeight);
    if (finishedLightFrame!=frameNumber && stage_light_view(frameNumber,worldPass.surface.color_va)) {
        auto &attachment=depths.at({state.zeta_va,rt->hostWidth,rt->hostHeight});
        if (attachment.sampled) applyStageEffects(*rt,attachment.sampled.Get());
        finishedLightFrame=frameNumber;
    }
    if (arena || electric) {
        // Blend over the lit world with its original depth attachment.
        // Preserve the veil's depth for camera interpolation, before the HUD.
        bindWorld();
        if (arena) draw_survival_walls(device.Get(),ctx.Get(),worldPass.surface,*arena,
                                       arenaPass.camera,arenaPass.biasX,arenaPass.biasY);
        if (electric) drawSwordLightning(worldPass.surface,arenaPass.camera,arenaPass.biasX,arenaPass.biasY);
        ctx->VSSetShader(vs.Get(),nullptr,0);
        ctx->IASetInputLayout(layout.Get());
    }
    if (recomp_debug_antialias()) antialiasWorld(*rt);
    if (!museum && recomp_debug_frame_rate()>60 && cameraFrame)
        captureWorldImage(*rt,depths.at({state.zeta_va,rt->hostWidth,rt->hostHeight}).sampled.Get(),vortex);
    // Start the expensive world commands while the guest submits its HUD.
    if (finishedLightFrame==frameNumber) ctx->Flush();
    rt->dirty=true;
}
void drawScene(const Nv2aSurface *surface, const Nv2aBatch *batch)
{
    const bool museum=story_museum_active();
    const auto *arena=survival::activeArena();
    const bool electric=!museum && lightning::equipped();
    if (museum || crystal_lake_world_visible() || wardrobe_vortex_visible() || arena || electric || recomp_debug_frame_rate()>60 || recomp_debug_antialias()) {
        const auto &r=*batch->state;
        if (surface->width==640 && surface->height==480 && r.zeta_va && r.depth_test_enable && r.depth_write &&
            batch->count && batch->vertices[0].rhw!=1.f) {
            if (worldPass.frame!=frameNumber && (!museum || museum_world_visible()))
                worldPass={*surface,r,frameNumber,true};
            else if (worldPass.pending && surface->color_va==worldPass.surface.color_va)
                worldPass.depth=r;
            if ((arena || electric) && arenaPass.frame!=frameNumber && worldPass.pending &&
                surface->color_va==worldPass.surface.color_va && batch->texture &&
                stage_geometry_view(batch->position_stream,*surface,arenaPass.biasX,arenaPass.biasY) &&
                recomp_player_view_visible()) {
                const auto &camera=stage_world_camera(frameNumber);
                if (camera.stage && !camera.overlay) {
                    arenaPass.arena=arena;
                    arenaPass.electric=electric;
                    arenaPass.camera=camera;
                    arenaPass.frame=frameNumber;
                    arenaPass.color=surface->color_va;
                    arenaPass.depth=r.zeta_va;
                }
            }
        }
        if (worldPass.pending && museum && surface->color_va==worldPass.surface.color_va)
            museum_capture_world_camera(*surface,*batch,frameNumber);
    }
    if (worldPass.pending) {
        for (auto texture:batch->stages) {
            if (texture && texture->offset==worldPass.surface.color_va) {
                finishWorldPass();
                break;
            }
        }
    }
    draw(surface, batch);
    draw_town_backdrop(*surface, *batch, frameNumber, draw);
}
// Record low-frequency, numeric diagnostics in the existing local game log.
// Measure frames delivered by the game, before optional interpolation.
void sampleSurvival(uint64_t now,unsigned rate)
{
    static uint64_t previous, duration;
    static unsigned frames, slow;
    static float lastTime;
    const float seconds=survival_active() ? survival::elapsed() : 0.f;
    if (seconds<=0.f || seconds<lastTime) {
        duration=frames=slow=0;
        previous=0;
    }
    if (seconds>lastTime && previous && now>previous) {
        const auto delta=now-previous;
        duration+=delta;
        ++frames;
        if (delta>1500000000ull/std::max(1u,std::min(60u,rate))) ++slow;
        if (duration>=15000000000ull) {
            const auto counters=survival::counters();
            xbox_log(XBOX_LOG_INFO,"PERF","SURV map=%u wave=%u sec=%u fps=%u slow=%u audio_ms=%u underruns=%u",
                     survival_selected(),counters.wave,counters.seconds,
                     unsigned((frames*1000000000ull+duration/2)/duration),slow,
                     unsigned(std::max(0,xa2_queued_samples())/48),xa2_underruns());
            duration=frames=slow=0;
        }
    }
    previous=seconds>lastTime ? now : 0;
    lastTime=seconds;
}

// The 30 fps presentation mode uses the same guest cadence as the default
// 60 fps mode. Retail controller and dialogue routines also count updates.
bool displayDue(uint64_t now, unsigned rate)
{
    static uint64_t next;
    static unsigned previousRate;
    if (rate != previousRate) {
        next = 0;
        previousRate = rate;
    }
    if (rate >= 60) return true;
    const uint64_t period = 1000000000ull / rate;
    // Select the closest game frame to each presentation deadline.
    if (now + 1000000000ull / 120 < next) return false;
    next = (next && now < next + period ? next : now) + period;
    return true;
}
struct ScanoutPass {
    unsigned width{}, height{};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11ShaderResourceView> srv;

    bool prepare(unsigned w, unsigned h) {
        if (texture && width==w && height==h) return true;
        ScanoutPass next;
        auto desc=textureDesc(w,h,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
        if (FAILED(device->CreateTexture2D(&desc,nullptr,&next.texture)) ||
            FAILED(device->CreateRenderTargetView(next.texture.Get(),nullptr,&next.target)) ||
            FAILED(device->CreateShaderResourceView(next.texture.Get(),nullptr,&next.srv))) return false;
        next.width=w; next.height=h;
        *this=std::move(next);
        return true;
    }
};
// Only one scanout is mapped at a time, even as the game alternates
// back buffers. Keep a single host staging texture and one native-size
// guest staging texture for the supersampling path.
struct Readback {
    unsigned width{},height{};
    ComPtr<ID3D11Texture2D> texture;
    bool prepare(unsigned w,unsigned h) {
        if (texture && width==w && height==h) return true;
        auto d=textureDesc(w,h,DXGI_FORMAT_B8G8R8A8_UNORM,0);
        d.Usage=D3D11_USAGE_STAGING;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        texture.Reset();
        if (FAILED(device->CreateTexture2D(&d,nullptr,&texture))) return false;
        width=w; height=h;
        return true;
    }
};
Readback hostRead,guestRead;
ScanoutPass filtered, windowFrame, guestFrame;
ScanoutPass worldImage,inkScaled;
unsigned worldImageFrame=~0u;
FrameCamera worldCamera{};

void drawScreen(ID3D11ShaderResourceView *source,ID3D11RenderTargetView *dest,unsigned width,unsigned height,
                ID3D11PixelShader *shader,ID3D11BlendState *blend=nullptr) {
    D3D11_SAMPLER_DESC sd{};
    sd.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU=sd.AddressV=sd.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc=D3D11_COMPARISON_ALWAYS;
    auto *sampler=samplers.get(sd,&ID3D11Device::CreateSamplerState);
    ctx->OMSetRenderTargets(1,&dest,nullptr);
    ctx->OMSetBlendState(blend,nullptr,~0u);
    ctx->OMSetDepthStencilState(nullptr,0);
    ctx->RSSetState(nullptr);
    D3D11_VIEWPORT vp={0,0,float(width),float(height),0,1};
    ctx->RSSetViewports(1,&vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(screenVertex.Get(),nullptr,0);
    ctx->PSSetShader(shader,nullptr,0);
    ctx->PSSetSamplers(0,1,&sampler);
    ctx->PSSetShaderResources(0,1,&source);
    ctx->Draw(3,0);
    ID3D11ShaderResourceView *none=nullptr;
    ctx->PSSetShaderResources(0,1,&none);
    ctx->OMSetRenderTargets(0,nullptr,nullptr);
    ctx->VSSetShader(vs.Get(),nullptr,0);
    ctx->IASetInputLayout(layout.Get());
}
void drawScanout(ID3D11ShaderResourceView *source,ScanoutPass &dest,ID3D11PixelShader *shader) {
    drawScreen(source,dest.target.Get(),dest.width,dest.height,shader);
}
struct ScanoutSize { unsigned width,height; };
ScanoutSize scanoutSize(const Target &t) {
    const unsigned extent=xbox_FramebufferClientExtent();
    const unsigned cw=LOWORD(extent), ch=HIWORD(extent);
    if (!cw || !ch || (cw>=t.hostWidth && ch>=t.hostHeight))
        return {t.hostWidth,t.hostHeight};
    const double ratio=std::min(double(cw)/t.hostWidth,double(ch)/t.hostHeight);
    return {std::max(1u,unsigned(std::lround(t.hostWidth*ratio))),
            std::max(1u,unsigned(std::lround(t.hostHeight*ratio)))};
}
void captureWorldImage(Target &rt,ID3D11ShaderResourceView *depthView,const VortexFootprint &vortex) {
    Constants lens{};
    if (!depthView || worldImageFrame==frameNumber ||
        !stage_frame_camera(frameNumber,worldCamera,worldPass.surface,lens.viewport)) return;
    // Pack depth as we filter into the presenter's size. No separate
    // full-resolution pre-HUD color/depth copy is needed for supersampling.
    const auto size=scanoutSize(rt);
    const bool scaled=size.width!=rt.hostWidth || size.height!=rt.hostHeight;
    auto *shader=scaled ? cameraDownsample.Get() : cameraFrame.Get();
    if (!shader || !worldImage.prepare(size.width,size.height)) return;
    ctx->OMSetRenderTargets(0,nullptr,nullptr);
    lens.viewport[2]=vortex.u;
    lens.viewport[3]=vortex.v;
    lens.finishView[0]=vortex.inverseWidth;
    lens.finishView[1]=vortex.inverseHeight;
    lens.finishView[2]=vortex.depth;
    bindDrawConstants(lens);
    ctx->PSSetShaderResources(1,1,&depthView);
    drawScanout(rt.srv.Get(),worldImage,shader);
    ID3D11ShaderResourceView *none=nullptr;
    ctx->PSSetShaderResources(1,1,&none);
    worldImageFrame=frameNumber;
}
void antialiasWorld(Target &rt) {
    if(rt.antialiasFrame==frameNumber || !filtered.prepare(rt.hostWidth,rt.hostHeight)) return;
    drawScanout(rt.srv.Get(),filtered,fxaa.Get());
    // Both color buffers have identical descriptors. Keep the resolved
    // buffer for HUD drawing and reuse the old color buffer on the next pass.
    rt.texture.Swap(filtered.texture);
    rt.rtv.Swap(filtered.target);
    rt.srv.Swap(filtered.srv);
    rt.antialiasFrame=frameNumber;
}
void applyStageEffects(Target &rt,ID3D11ShaderResourceView *worldDepth) {
    static ScanoutPass glowA,glowB,shadow;
    // Composite against the original full-resolution depth so thin objects
    // retain their edge while the soft visibility and bloom use fewer pixels.
    const unsigned h=std::max(1u,std::min(640u,(rt.hostHeight*3+7)/8));
    const unsigned w=std::max(1u,unsigned(std::lround(double(rt.hostWidth)*h/rt.hostHeight)));
    if (!lightComposite || !shadow.prepare(w,h) || !glowA.prepare((w+1)/2,(h+1)/2) ||
        !glowB.prepare(glowA.width,glowA.height)) return;
    D3D11_BLEND_DESC desc{};
    auto &blend=desc.RenderTarget[0];
    blend.BlendEnable=TRUE;
    blend.SrcBlend=D3D11_BLEND_ONE; blend.DestBlend=D3D11_BLEND_SRC_ALPHA; blend.BlendOp=D3D11_BLEND_OP_ADD;
    blend.SrcBlendAlpha=D3D11_BLEND_ZERO; blend.DestBlendAlpha=D3D11_BLEND_ONE; blend.BlendOpAlpha=D3D11_BLEND_OP_ADD;
    blend.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN|D3D11_COLOR_WRITE_ENABLE_BLUE;
    auto *compositeBlend=blendStates.get(desc,&ID3D11Device::CreateBlendState);
    if (!compositeBlend) return;
    bind_stage_lights(ctx.Get());
    ctx->OMSetRenderTargets(0,nullptr,nullptr);
    stageShadows.render(device.Get(),ctx.Get(),frameNumber,rt.hostWidth,rt.hostHeight);
    drawScanout(rt.srv.Get(),glowA,highlights.Get());
    drawScanout(glowA.srv.Get(),glowB,blurX.Get());
    drawScanout(glowB.srv.Get(),glowA,blurY.Get());
    ctx->PSSetShaderResources(1,1,&worldDepth);
    ID3D11ShaderResourceView *actors=rt.maskFrame==frameNumber ? rt.actorView.Get() : nullptr;
    ctx->PSSetShaderResources(7,1,&actors);
    drawScanout(nullptr,shadow,contactShadows.Get());
    ctx->PSSetShaderResources(2,1,shadow.srv.GetAddressOf());
    drawScreen(glowA.srv.Get(),rt.rtv.Get(),rt.hostWidth,rt.hostHeight,lightComposite.Get(),compositeBlend);
    ID3D11ShaderResourceView *empty[2]{};
    ctx->PSSetShaderResources(1,2,empty);
    ctx->PSSetShaderResources(6,1,empty);
    ctx->PSSetShaderResources(7,1,empty);
}
void sync()
{
    finishWorldPass();
    drawStateValid=false;
    static FILE *audit=[](){auto path=std::getenv("RECOMP_RENDER_AUDIT");return path && *path ? std::fopen(path,"w") : nullptr;}();
    renderAudit=audit;
    if (audit) {
        std::fprintf(audit,"%llu,%u,%u,%u,%u,%u,%u,%u\n",(unsigned long long)xbox_HostNowNs(),frameNumber,
            frameAudit.perspective,frameAudit.lit,frameAudit.late,frameAudit.character,frameAudit.stop,finishedLightFrame==frameNumber);
        if (!(frameNumber%60)) std::fflush(audit);
        frameAudit={};
    }
    flushTriangles();
    auto it = targets.find(nv2a_backend_scanout_address());
    if (it == targets.end())
        return;
    auto &t = it->second;
    if (!t.dirty || t.pitch < t.width * 4)
        return;
    uint8_t *out = nv2a_backend_surface_memory(it->first, (uint64_t)(t.height - 1) * t.pitch + t.width * 4);
    if (!out)
        return;
    uint64_t startRead = xbox_HostNowNs();
    auto *source = t.texture.Get();
    auto *view = t.srv.Get();
    if (recomp_debug_antialias() && t.antialiasFrame!=frameNumber && filtered.prepare(t.hostWidth,t.hostHeight)) {
        drawScanout(view,filtered,fxaa.Get());
        source=filtered.texture.Get(); view=filtered.srv.Get();
    }
    // Render at the selected resolution. When supersampling, send only the
    // visible window pixels across the GPU/CPU boundary and into the presenter.
    unsigned scanW=t.hostWidth, scanH=t.hostHeight;
    const auto size=scanoutSize(t);
    const bool scaled=(size.width!=scanW || size.height!=scanH) &&
        windowFrame.prepare(size.width,size.height) && guestFrame.prepare(t.width,t.height) &&
        guestRead.prepare(t.width,t.height) && hostRead.prepare(size.width,size.height);
    if (scaled) {
        scanW=size.width; scanH=size.height;
        drawScanout(view,windowFrame,downsample.Get());
        ctx->CopyResource(hostRead.texture.Get(),windowFrame.texture.Get());
        // Guest readback uses its own point sample of the full-resolution image.
        drawScanout(view,guestFrame,guestPixel.Get());
        ctx->CopyResource(guestRead.texture.Get(),guestFrame.texture.Get());
    } else {
        if (!hostRead.prepare(scanW,scanH)) return;
        ctx->CopyResource(hostRead.texture.Get(),source);
    }
    auto *staging=hostRead.texture.Get();
    // Let the GPU finish the copy during the existing frame wait. Mapping
    // immediately can spin a CPU core inside the driver until the copy lands.
    static uint64_t deadline,previous;
    constexpr uint64_t wakeLead=1200000ull;
    if (deadline>startRead+wakeLead) {
        ctx->Flush();
        const uint64_t sent=xbox_HostNowNs();
        if (deadline>sent+wakeLead) {
            xbox_HostSleepNs(deadline-sent-wakeLead);
            startRead+=xbox_HostNowNs()-sent;
        }
    }
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m)))
        return;

    // Pace the moment each completed frame is published. Sleeping afterwards
    // lets the cost of the next street or crowd appear as visible timing jitter.
    // Museum navigation is time based and has no combat simulation. A single
    // image-plane shift at the follow-camera distance makes nearby plinths
    // and distant walls judder in opposite directions. Render the actual
    // first-person view at the selected rate, including its parallax.
    const unsigned rate=recomp_debug_frame_rate();
    const bool movingView=rate>60 && recomp_interpolate_view();
    const bool visitor=movingView && museum_world_visible();
    const uint64_t period=1000000000ull/(visitor ? rate : 60u);
    uint64_t ready=xbox_HostNowNs();
    static const bool timing=[] {
        const char *value=getenv("RECOMP_GPU_TIMING");
        return value && *value && strcmp(value,"0")!=0;
    }();
    if(timing && previous && ready-previous>40000000ull)
        fprintf(stderr,"[SLOWFRAME] t=%llu frame %.2f ms, GPU readback %.2f ms\n",
                (unsigned long long)ready,(ready-previous)/1.e6,(ready-startRead)/1.e6);
    while (ready<deadline) {
        xbox_HostSleepNs(deadline-ready);
        ready=xbox_HostNowNs();
    }
    previous=ready;
    // Absorb short overruns while preserving the normal 60 Hz cadence.
    deadline=(deadline && ready-deadline<period/4 ? deadline : ready)+period;
    reflections.capture(ctx.Get(),frameNumber,ready,m,scanW,scanH);
    const bool interpolate=movingView && !visitor;
    frame_interpolation_set_rate((interpolate || rate<=60) ? rate : 0);
    if (displayDue(ready, rate)) {
        if (interpolate && worldImageFrame==frameNumber && worldImage.width==scanW && worldImage.height==scanH) {
            ID3D11Texture2D *ink=t.inkFrame==frameNumber ? t.ink.Get() : nullptr;
            if (scaled && ink) {
                if(inkScaled.prepare(scanW,scanH)){
                    drawScanout(t.inkView.Get(),inkScaled,downsample.Get());ink=inkScaled.texture.Get();
                } else ink=nullptr;
            }
            frame_interpolation_share(device.Get(),ctx.Get(),worldImage.texture.Get(),ink,ready,&worldCamera);
        }
        xbox_FramebufferPublishHostAt(m.pData, m.RowPitch, scanW, scanH,ready);
        sampleSurvival(ready,rate);
        static FILE *trace = []() -> FILE * {
            const char *path = getenv("RECOMP_FRAME_TIMES");
            return path ? fopen(path, "w") : nullptr;
        }();
        static uint64_t previousDisplay;
        if (trace && previousDisplay)
            fprintf(trace, "%llu,%llu\n", (unsigned long long)ready, (unsigned long long)(ready - previousDisplay));
        previousDisplay = ready;
    }
    if (scaled) {
        ctx->Unmap(staging,0);
        staging=guestRead.texture.Get();
        if (FAILED(ctx->Map(staging,0,D3D11_MAP_READ,0,&m))) return;
    }
    for (unsigned y = 0; y < t.height; ++y)
    {
        unsigned sy = scaled || t.height == t.hostHeight ? y : (2 * y + 1) * t.hostHeight / (2 * t.height);
        auto *from = (const uint32_t *)((const uint8_t *)m.pData + (size_t)sy * m.RowPitch);
        auto *to = (uint32_t *)(out + (size_t)y * t.pitch);
        if (scaled || t.width == t.hostWidth)
            memcpy(to, from, t.width * 4);
        else
            for (unsigned x = 0; x < t.width; ++x)
                to[x] = from[t.guestSampleX[x]];
    }
    ctx->Unmap(staging, 0);
    t.dirty = false;
    // Drop optional targets when the player lowers settings. Pauses and
    // camera cuts can temporarily suppress interpolation at the same rate.
    if (rate<=60 && (worldImage.texture || inkScaled.texture)) {
        worldImage={}; inkScaled={}; worldImageFrame=~0u;
        for (auto &entry:targets) {
            auto &surface=entry.second;
            surface.ink.Reset(); surface.inkView.Reset(); surface.inkTarget.Reset();
            surface.inkFrame=~0u;
        }
    }
    if (filtered.texture && !recomp_debug_antialias()) filtered={};
    // Switch after publishing a complete frame. Offscreen Xbox surfaces keep
    // their original contents and sizes. Full-frame targets resize on use.
    const auto requested = recomp_display_size();
    if (highDefinition && (requested.width != outputWidth || requested.height != outputHeight)) {
        for (auto depthIt = depths.begin(); depthIt != depths.end();) {
            if (std::get<1>(depthIt->first) == outputWidth && std::get<2>(depthIt->first) == outputHeight)
                depthIt = depths.erase(depthIt);
            else ++depthIt;
        }
        windowFrame={}; guestFrame={}; guestRead={};
        outputWidth = requested.width;
        outputHeight = requested.height;
        fprintf(stderr,"[D3D11] Render resolution %ux%u\n",outputWidth,outputHeight);
    }
    // Reclaim textures belonging to areas the player has left.
    if (++frameNumber % 300 == 0)
    {
        for (auto image = images.begin(); image != images.end();)
        {
            if (frameNumber - image->second.lastUsed > 300)
                image = images.erase(image);
            else
                ++image;
        }
    }
}
bool compile(const char *fn, const char *profile, ComPtr<ID3DBlob> &code, bool stageLighting=false)
{
    ComPtr<ID3DBlob> err;
    const D3D_SHADER_MACRO defines[]={{"STAGE_LIGHTING","1"},{nullptr,nullptr}};
    HRESULT hr = D3DCompile(level_hlsl, sizeof(level_hlsl) - 1, "level_shaders", stageLighting ? defines : nullptr, nullptr, fn, profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, &code, &err);
    if (FAILED(hr))
        fprintf(stderr, "[D3D11] %s: %s\n", fn, err ? (char *)err->GetBufferPointer() : "shader compiler unavailable");
    return SUCCEEDED(hr);
}
} // namespace
extern "C" int recomp_frontend_widescreen(void) { return highDefinition && recomp_display_size().height != 480; }
extern "C" float recomp_frontend_aspect(void) {
    const auto size = recomp_display_size();
    return highDefinition ? float(size.width)/size.height : 16.f/9.f;
}

extern "C" int recomp_init_level_renderer(void)
{
    D3D_FEATURE_LEVEL level;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                   &device, &level, &ctx);
    if (FAILED(hr) || level < D3D_FEATURE_LEVEL_11_0)
        return 0;
    ComPtr<ID3DBlob> v, p;
    if (!compile("vs_main", "vs_5_0", v) || !compile("ps_main", "ps_5_0", p))
        return 0;
    if (FAILED(device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs)) ||
        FAILED(device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps)))
        return 0;
    auto makeMaterial = [](const char *name, ComPtr<ID3D11PixelShader> &shader, bool stageLighting=false) {
        ComPtr<ID3DBlob> blob;
        return compile(name, "ps_5_0", blob,stageLighting) &&
               SUCCEEDED(device->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &shader));
    };
    if (!makeMaterial("ps_vertex_material", vertexMaterial) ||
        !makeMaterial("ps_constant_material", constantMaterial) || !makeMaterial("ps_solid", solidMaterial) ||
        !makeMaterial("ps_resolve", resolve))
        return 0;
    makeMaterial("ps_screen_glyph",screenGlyph);
    makeMaterial("ps_camera_frame",cameraFrame);
    makeMaterial("ps_camera_downsample",cameraDownsample);
    if (!makeMaterial("ps_mark_vertex",stageVertex,true) ||
        !makeMaterial("ps_mark_resolve",stageResolve,true) || !makeMaterial("ps_mark_main",stageCombiner,true))
        stageCombiner.Reset();
    if (!makeMaterial("ps_stage_highlights",highlights,true) || !makeMaterial("ps_stage_blur_x",blurX,true) ||
        !makeMaterial("ps_stage_blur_y",blurY,true) || !makeMaterial("ps_stage_shadows",contactShadows,true) ||
        !makeMaterial("ps_stage_composite",lightComposite,true))
        lightComposite.Reset();
    ComPtr<ID3DBlob> casterCode,cutoutCode;
    if (lightComposite && (!compile("vs_stage_caster","vs_5_0",casterCode,true) ||
        !compile("ps_stage_cutout","ps_5_0",cutoutCode,true) ||
        !stageShadows.initialize(device.Get(),casterCode.Get(),cutoutCode.Get())))
        std::fprintf(stderr,"[LIGHTS] Shadow map unavailable\n");
    ComPtr<ID3DBlob> screen;
    if (!compile("vs_screen","vs_5_0",screen) ||
        FAILED(device->CreateVertexShader(screen->GetBufferPointer(),screen->GetBufferSize(),nullptr,&screenVertex)) ||
        !makeMaterial("ps_fxaa",fxaa) || !makeMaterial("ps_downsample",downsample) ||
        !makeMaterial("ps_guest_pixel",guestPixel)) return 0;
    D3D11_INPUT_ELEMENT_DESC e[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32_UINT, 0, offsetof(Nv2aVertex, diffuse), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_R32_UINT, 0, offsetof(Nv2aVertex, specular), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Nv2aVertex, texcoord), D3D11_INPUT_PER_VERTEX_DATA,
         0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA,
         0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA,
         0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT, D3D11_INPUT_PER_VERTEX_DATA,
         0},
        {"FOG", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(Nv2aVertex, fog), D3D11_INPUT_PER_VERTEX_DATA, 0}};
    if (FAILED(device->CreateInputLayout(e, ARRAYSIZE(e), v->GetBufferPointer(), v->GetBufferSize(), &layout)))
        return 0;
    D3D11_BUFFER_DESC d = {};
    d.ByteWidth = sizeof(Constants);
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&d, nullptr, &constants)))
        return 0;
    auto td = textureDesc(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_BIND_SHADER_RESOURCE);
    unsigned pixel = ~0u;
    D3D11_SUBRESOURCE_DATA sub = {&pixel, 4, 0};
    ComPtr<ID3D11Texture2D> t;
    if (FAILED(device->CreateTexture2D(&td, &sub, &t)) ||
        FAILED(device->CreateShaderResourceView(t.Get(), nullptr, &white)))
        return 0;
    ID3D11Buffer *cb = constants.Get();
    ctx->VSSetConstantBuffers(0, 1, &cb);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->IASetInputLayout(layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    static const Nv2aBackend backend = {clear, drawScene, nullptr};
    nv2a_backend_register_with_present_sync(&backend, sync);
    const char *wide = getenv("RECOMP_VIDEO_WIDESCREEN");
    highDefinition = wide && !strcmp(wide, "1");
    recomp_debug_enable_video(highDefinition);
    if (highDefinition)
    {
        const auto size = recomp_display_size();
        outputWidth = size.width;
        outputHeight = size.height;
        xbox_FramebufferConfigureHostSize(outputWidth, outputHeight);
        fprintf(stderr, "[D3D11] Native %ux%u output enabled\n",outputWidth,outputHeight);
    } else xbox_FramebufferConfigureHostSize(640, 480);
    fprintf(stderr, "[D3D11] Hardware renderer active\n");
    return 1;
}
