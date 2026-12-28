#include "ui_textures.h"
#include "debug_menu_art.h"
#include "remap_icons.h"
#include "pad_art.h"
#include "effect_filter.h"
#include <d3dcompiler.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace {
using namespace artwork_catalog;
void makeRemapAtlas(ID3D11Device *device, ID3D11DeviceContext *context, const uint8_t *stick,
                    const uint8_t *palette, ComPtr<ID3D11ShaderResourceView> &view, bool ps) {
    std::vector<uint32_t> pixels(REMAP_ATLAS_SIDE*REMAP_ATLAS_SIDE);
    if (!build_remap_icons(pixels.data(),stick,palette,ps)) return;
    D3D11_TEXTURE2D_DESC d{};
    d.Width=d.Height=REMAP_ATLAS_SIDE;
    d.ArraySize=d.SampleDesc.Count=1;
    d.MipLevels=3; // Each symbol still has its own gutter at the smallest mip.
    d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    d.MiscFlags=D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(device->CreateTexture2D(&d,nullptr,&tex)) ||
        FAILED(device->CreateShaderResourceView(tex.Get(),nullptr,&view))) return;
    context->UpdateSubresource(tex.Get(),0,nullptr,pixels.data(),REMAP_ATLAS_SIDE*sizeof(uint32_t),0);
    context->GenerateMips(view.Get());
}

// Cubic reconstruction in associated alpha keeps the contour of each sprite clean.
// Clamp at the four nearest texels to avoid ringing on lettering and alpha cutouts.
constexpr char shaderSource[] = R"(
Texture2D<float4> src : register(t0);
RWTexture2D<float4> dst : register(u0);
float4 weights(float t) {
    float t2=t*t, t3=t2*t;
    return float4(-.5*t+t2-.5*t3,1-2.5*t2+1.5*t3,.5*t+2*t2-1.5*t3,-.5*t2+.5*t3);
}
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w,h;
    src.GetDimensions(w,h);
    if (any(id.xy >= uint2(w,h)*UI_SCALE)) return;
    float2 p=(float2(id.xy)+.5)/UI_SCALE-.5;
    int2 base=(int2)floor(p);
    float4 wx=weights(frac(p.x)), wy=weights(frac(p.y));
    float4 accum=0, lo=1, hi=0;
    float3 straight=0;
    [unroll] for (int y=0; y<4; ++y) {
        [unroll] for (int x=0; x<4; ++x) {
            int2 pos=clamp(base+int2(x-1,y-1),int2(0,0),int2(w-1,h-1));
            float4 c=src.Load(int3(pos,0));
            float weight=wx[x]*wy[y];
            straight+=weight*c.rgb;
            accum+=weight*float4(c.rgb*c.a,c.a);
            if ((x==1 || x==2) && (y==1 || y==2)) { lo=min(lo,c); hi=max(hi,c); }
        }
    }
    float3 rgb=accum.a > .004 ? accum.rgb/max(.004,accum.a) : straight;
    float4 pixel=clamp(float4(rgb,accum.a),lo,hi);
#if UI_SCALE == 8
    // The DXT5 font stores ink coverage in both RGB and alpha. Narrow its
    // soft edge while retaining thin strokes and punctuation.
    float ink=pixel.a;
    pixel.a=lerp(ink,smoothstep(.10,.88,ink),.68);
    pixel.rgb=lerp(pixel.rgb,max(pixel.rgb,sqrt(ink)),.65);
#endif
    dst[id.xy]=pixel;
})";
ComPtr<ID3D11ComputeShader> compileFilter(ID3D11Device *device, const char *scale) {
    ComPtr<ID3DBlob> code, error;
    ComPtr<ID3D11ComputeShader> shader;
    const D3D_SHADER_MACRO defines[] = {{"UI_SCALE", scale}, {nullptr, nullptr}};
    const char *source = scale ? shaderSource : effectFilterSource;
    if (SUCCEEDED(D3DCompile(source,strlen(source),nullptr,scale ? defines : nullptr,nullptr,
                             "main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error)))
        device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&shader);
    else if (error) fprintf(stderr,"[D3D11] %s filter: %s\n",scale ? "UI" : "Particle",static_cast<char *>(error->GetBufferPointer()));
    return shader;
}
}

unsigned upscale_game_texture(ID3D11Device *device, ID3D11DeviceContext *context,
                        unsigned width, unsigned height, unsigned color, unsigned mipLevels,
                        const uint8_t *pixels, unsigned bytes, const uint8_t *palette, bool enhanced, bool &switchable, UiSprite &sprite,
                        ComPtr<ID3D11ShaderResourceView> &view, ComPtr<ID3D11ShaderResourceView> &remapIcons,
                        bool ps, bool &controllerArt) {
    if (bytes < 16 || width > 1024 || height > 1024) return 0;
    const auto &catalog = artwork();
    auto group = catalog.find({width,height,color,bytes,fingerprint(pixels,16)});
    if (group == catalog.end()) return 0;
    uint64_t hash = fingerprint(pixels,bytes);
    if (palette) hash = fingerprint(palette,1024,hash);
    auto match = group->second.find(hash);
    if (match == group->second.end()) return 0;
    sprite = match->second.sprite;
    if (sprite == UiSprite::fog || sprite == UiSprite::autumnLeaf) return 0;
    const auto &tag=match->second.tag;
    if (tag=="stic" && width==64 && height==64 && palette) {
        controllerArt=true;
        makeRemapAtlas(device,context,pixels,palette,remapIcons,ps);
    }
    // FONTS stores each face as its own 32px texture. FNSGFX also has a
    // "squr" tag, so match the disc font pack, not the tag alone.
    if (match->second.face>=0) {
        controllerArt=true;
        if (ps) {
            constexpr unsigned side=pad_art::side;
            std::vector<uint32_t> data(side*side);
            pad_art::face(data.data(),match->second.face);
            D3D11_TEXTURE2D_DESC d{};
            d.Width=d.Height=side; d.ArraySize=d.SampleDesc.Count=1;
            d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
            d.MiscFlags=D3D11_RESOURCE_MISC_GENERATE_MIPS;
            ComPtr<ID3D11Texture2D> tex;
            ComPtr<ID3D11ShaderResourceView> icon;
            if (SUCCEEDED(device->CreateTexture2D(&d,nullptr,&tex)) &&
                SUCCEEDED(device->CreateShaderResourceView(tex.Get(),nullptr,&icon))) {
                context->UpdateSubresource(tex.Get(),0,nullptr,data.data(),side*sizeof(uint32_t),0);
                context->GenerateMips(icon.Get());
                view.Swap(icon);
                return 2;
            }
        }
    }
    switchable = true;
    if (!enhanced) return 0;
    const EffectArt &effect = match->second.effect;
    const bool isEffect = effect.kind != Effect::none;
    const bool isFont = match->second.tag == "futr";
    unsigned addedMips = isFont ? 3 : 2;
    ID3D11ComputeShader *shader;
    ID3D11Buffer *parameters = nullptr;
    if (isEffect) {
        static const auto filter = compileFilter(device,nullptr);
        static const auto buffer = [](ID3D11Device *d) {
            ComPtr<ID3D11Buffer> result;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth=16; desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            d->CreateBuffer(&desc,nullptr,&result);
            return result;
        }(device);
        shader = filter.Get();
        parameters = buffer.Get();
        if (!parameters) return 0;
        // Preserve close-up detail without expanding the large flipbooks to 2K.
        if (width >= 256 || height >= 256) addedMips = 1;
    } else if (isFont) {
        static const auto filter = compileFilter(device,"8");
        shader = filter.Get();
    } else {
        static const auto filter = compileFilter(device,"4");
        shader = filter.Get();
    }
    if (!shader) return 0;

    D3D11_TEXTURE2D_DESC d{};
    d.Width = width << addedMips; d.Height = height << addedMips;
    d.ArraySize = d.SampleDesc.Count = 1;
    d.MipLevels = mipLevels+addedMips;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11UnorderedAccessView> output;
    ComPtr<ID3D11ShaderResourceView> enlarged;
    if (FAILED(device->CreateTexture2D(&d,nullptr,&texture)) ||
        FAILED(device->CreateUnorderedAccessView(texture.Get(),nullptr,&output)) ||
        FAILED(device->CreateShaderResourceView(texture.Get(),nullptr,&enlarged))) return 0;
    if (parameters) {
        const uint32_t settings[] = {uint32_t(effect.kind),effect.columns,effect.rows,1u<<addedMips};
        context->UpdateSubresource(parameters,0,nullptr,settings,0,0);
        context->CSSetConstantBuffers(0,1,&parameters);
    }
    context->CSSetShader(shader,nullptr,0);
    context->CSSetShaderResources(0,1,view.GetAddressOf());
    context->CSSetUnorderedAccessViews(0,1,output.GetAddressOf(),nullptr);
    context->Dispatch((d.Width+7)/8,(d.Height+7)/8,1);
    ID3D11ShaderResourceView *noInput = nullptr;
    ID3D11UnorderedAccessView *noOutput = nullptr;
    context->CSSetUnorderedAccessViews(0,1,&noOutput,nullptr);
    context->CSSetShaderResources(0,1,&noInput);
    context->CSSetShader(nullptr,nullptr,0);
    if (parameters) {
        ID3D11Buffer *empty = nullptr;
        context->CSSetConstantBuffers(0,1,&empty);
    }
    context->GenerateMips(enlarged.Get());
    view.Swap(enlarged);
    static const bool trace = getenv("RECOMP_TRACE_UI") != nullptr;
    if (trace) fprintf(stderr,"[%s] %s %ux%u -> %ux%u\n",isEffect ? "FX" : "UI",match->second.tag.c_str(),width,height,d.Width,d.Height);
    return addedMips;
}
