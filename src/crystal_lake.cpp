#include "crystal_lake.h"
#include "crystal_lake_shaders.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>
#include <vector>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
extern "C" {
#include "jason_arcade.h"
#include "platform/host_time.h"
ptrdiff_t xbox_GetMemoryOffset(void);
}

// The two actors still move through native collision. Only the pursuit heading
// needs a route when the player puts a solid object between them.
namespace {
struct LakeRoutes {
    static constexpr int width=192, height=144, size=width*height;
    static constexpr float x0=700.f-192, z0=1570.f-88;
    std::array<unsigned char,size> walk{};
    std::array<unsigned short,size> parent{}, queue{};
    int target=-1;
    LakeRoutes() {
        std::ifstream data(crystalLakeFile,std::ios::binary);
        char tag[4]{};
        if (data.seekg(-size-4,std::ios::end) && data.read(tag,4) &&
            !std::memcmp(tag,"NAV1",4) && data.read(reinterpret_cast<char*>(walk.data()),size)) {
            // Keep a closed border for the eight neighbours, even with a bad file.
            for (int i=0;i<width;++i) walk[i]=walk[size-1-i]=0;
            for (int i=0;i<size;i+=width) walk[i]=walk[i+width-1]=0;
        } else walk.fill(0);
    }

    int nearest(float x,float z) const {
        int col=int(std::round(x)), row=int(std::round(z));
        if (col<2 || row<2 || col>=width-2 || row>=height-2) return -1;
        if (walk[row*width+col]) return row*width+col;
        // A knockback can press either actor against the margin of a prop.
        int cell=-1;
        float best=10.f;
        for (int v=row-2;v<=row+2;++v) for (int u=col-2;u<=col+2;++u) {
            float d=(u-x)*(u-x)+(v-z)*(v-z);
            if (d<best && walk[v*width+u]) {best=d;cell=v*width+u;}
        }
        return cell;
    }

    bool visible(int a,int b) const {
        int x=a%width,z=a/width,dx=b%width-x,dz=b/width-z;
        int steps=std::max(std::abs(dx),std::abs(dz));
        for (int k=1;k<steps;++k) {
            float t=float(k)/steps;
            if (!walk[int(std::round(z+t*dz))*width+int(std::round(x+t*dx))]) return false;
        }
        return true;
    }

    // Only search on a blocked sightline, and reuse the field until Ash
    // moves to a different cell. Queue entries are unique, with no heap work.
    void routeTo(int goal) {
        if (target==goal) return;
        target=goal;
        parent.fill(0);
        parent[goal]=queue[0]=static_cast<unsigned short>(goal);
        int tail=1;
        for (int head=0;head<tail;++head) {
            int p=queue[head];
            for (int dv=-width;dv<=width;dv+=width) for (int du=-1;du<=1;++du) {
                int next=p+du+dv;
                if (parent[next] || !walk[next] || !walk[p+du] || !walk[p+dv]) continue;
                parent[next]=static_cast<unsigned short>(p);
                queue[tail++]=static_cast<unsigned short>(next);
            }
        }
    }
};
}

extern "C" int crystal_lake_waypoint(float x,float z,float *dx,float *dz) {
    static LakeRoutes map;
    x=(x-map.x0)*.5f;z=(z-map.z0)*.5f;
    int a=map.nearest(x,z),b=map.nearest(x+*dx*.5f,z+*dz*.5f);
    if (a<0 || b<0 || map.visible(a,b)) return 0;
    map.routeTo(b);
    int waypoint=map.parent[a];
    if (!waypoint) return 0;
    while (waypoint!=b && map.visible(a,map.parent[waypoint])) waypoint=map.parent[waypoint];
    *dx=(waypoint%map.width-x)*2.f;
    *dz=(waypoint/map.width-z)*2.f;
    return 1;
}

bool crystal_lake_world_visible() {
    if (!recomp_jason_live_visit()) return false;
    const auto mem=xbox_GetMemoryOffset();
    auto flag=[mem](unsigned address){return *reinterpret_cast<const unsigned*>(mem+address);};
    return flag(0x16d5d0)==1 && !flag(0x163d21c) && !flag(0x16379ac) &&
           flag(0x1619bdc)>=0x80000000u && flag(0x1619bdc)<0x84000000u &&
           !_stricmp(reinterpret_cast<const char*>(mem+0x163e5a0),"MAPS\\ARCBIN\\CRYSTALLAKE.BIN");
}

namespace {
using Microsoft::WRL::ComPtr;
using Float4=std::array<float,4>;
struct LakeCamera {
    std::array<float,16> view{},projection{};
    unsigned visit{},frame=~0u;
    bool capture(unsigned currentFrame) {
        const unsigned currentVisit=recomp_jason_live_visit();
        if (!currentVisit) return false;
        if (visit==currentVisit && frame==currentFrame) return true;
        const auto mem=xbox_GetMemoryOffset();
        std::array<float,16> v,p;
        std::memcpy(v.data(),reinterpret_cast<const void*>(mem+0x1651df4),sizeof v);
        std::memcpy(p.data(),reinterpret_cast<const void*>(mem+0x1370340),sizeof p);
        const float axis=v[2]*v[2]+v[6]*v[6]+v[10]*v[10];
        if (p[0]>1 && p[5]<-1 && p[11]==1 && p[14]>0 && axis>.98f && axis<1.02f &&
            std::isfinite(v[12]) && std::isfinite(v[13]) && std::isfinite(v[14])) {
            view=v; projection=p; visit=currentVisit; frame=currentFrame;
        }
        return visit==currentVisit;
    }
} camera;
struct LakeFrame {
    std::array<Float4,4> clip;
    Float4 eyeTime,right,up,forward,ash,boss;
    void read(const Nv2aSurface &s,float time) {
        const auto &v=camera.view,&p=camera.projection;
        const auto mem=xbox_GetMemoryOffset();
        constexpr std::array<float,3> origin{700,52,1570};
        const double range=((s.format>>4)&15)==1 ? 65535. : 16777215.;
        const double sx=2.*s.aa_sx*p[0]/s.width, sy=-2.*s.aa_sy*p[5]/s.height;
        for (int i=0;i<4;++i) {
            double x=v[4*i],y=v[4*i+1],z=v[4*i+2];
            if (i<3) eyeTime[i]=float(-(x*v[12]+y*v[13]+z*v[14])-origin[i]);
            else for (int k=0;k<3;++k) {
                x+=double(origin[k])*v[4*k];
                y+=double(origin[k])*v[4*k+1];
                z+=double(origin[k])*v[4*k+2];
            }
            clip[i]={float(x*sx),float(y*sy),float(z*(1.-p[10]/range)-(i==3?p[14]/range:0.)),float(z)};
        }
        right={v[0],v[4],v[8],float(1./sx)};
        up={v[1],v[5],v[9],float(1./sy)};
        forward={v[2],v[6],v[10],0};
        eyeTime[3]=time;
        auto feet=[&](uint32_t actor){
            Float4 at{0,0,0,0};
            if(actor>=0x80000000u && actor<0x84000000u) {
                const auto *position=reinterpret_cast<const float*>(mem+actor+0x98);
                for(int k=0;k<3;++k) at[k]=position[k]-origin[k];
                at[3]=1;
            }
            return at;
        };
        ash=feet(*reinterpret_cast<const uint32_t*>(mem+0x1619bdc));
        boss=feet(recomp_jason_actor());
    }
};

struct WinterScene {
    ComPtr<ID3D11Buffer> vertices,indices,frameBuffer;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11VertexShader> meshVS,skyVS,flakeVS;
    ComPtr<ID3D11PixelShader> meshPS,skyPS,flakePS;
    ComPtr<ID3D11ShaderResourceView> sign,material,baked,camp;
    ComPtr<ID3D11SamplerState> wrap;
    ComPtr<ID3D11BlendState> snowBlend;
    ComPtr<ID3D11DepthStencilState> transparentDepth;
    uint32_t count{};

    bool load(ID3D11Device *d,ID3D11DeviceContext *ctx) {
        std::ifstream in(crystalLakeFile,std::ios::binary);
        auto read=[&](void *p,size_t n){return bool(in.read(static_cast<char*>(p),n));};
        CrystalLakeHeader h{};
        if (!read(&h,sizeof h) || !h.valid()) return false;
        in.seekg(16ull*h.planLines,std::ios::cur);
        auto buffer=[&](unsigned bytes,unsigned bind,ComPtr<ID3D11Buffer> &result){
            std::vector<uint8_t> cpu(bytes);
            if (!read(cpu.data(),bytes)) return false;
            D3D11_BUFFER_DESC desc{};desc.ByteWidth=bytes;desc.BindFlags=bind;desc.Usage=D3D11_USAGE_IMMUTABLE;
            D3D11_SUBRESOURCE_DATA data{cpu.data(),0,0};
            return SUCCEEDED(d->CreateBuffer(&desc,&data,&result));
        };
        if (!buffer(40*h.vertices,D3D11_BIND_VERTEX_BUFFER,vertices) ||
            !buffer(4*h.indices,D3D11_BIND_INDEX_BUFFER,indices)) return false;
        auto texture=[&](unsigned w,unsigned height,ComPtr<ID3D11ShaderResourceView> &result, unsigned layers=1){
            std::vector<uint8_t> pixels(size_t(w)*height*4*layers);
            if (!read(pixels.data(),pixels.size())) return false;
            D3D11_TEXTURE2D_DESC desc{};desc.Width=w;desc.Height=height;desc.ArraySize=layers;
            desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
            desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;desc.MiscFlags=D3D11_RESOURCE_MISC_GENERATE_MIPS;
            ComPtr<ID3D11Texture2D> tex;
            if (FAILED(d->CreateTexture2D(&desc,nullptr,&tex)) || FAILED(d->CreateShaderResourceView(tex.Get(),nullptr,&result))) return false;
            tex->GetDesc(&desc);
            for (unsigned i=0;i<layers;++i)
                ctx->UpdateSubresource(tex.Get(),D3D11CalcSubresource(0,i,desc.MipLevels),nullptr,
                                       pixels.data()+size_t(w)*height*4*i,w*4,0);
            ctx->GenerateMips(result.Get());
            return true;
        };
        if (!texture(h.signWidth,h.signHeight,sign) || !texture(h.materialSide,h.materialSide,material) ||
            !texture(h.materialSide,h.materialSide,baked) || !texture(256,256,camp,17)) return false;
        auto compile=[](const char *entry,const char *profile,ComPtr<ID3DBlob> &code){
            ComPtr<ID3DBlob> error;
            HRESULT hr=D3DCompile(crystalLakeShaders,sizeof(crystalLakeShaders)-1,"Crystal Lake",nullptr,nullptr,
                                  entry,profile,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&error);
            if (FAILED(hr)) std::fprintf(stderr,"[LAKE] %s: %s\n",entry,error?static_cast<const char*>(error->GetBufferPointer()):"shader compile failed");
            return SUCCEEDED(hr);
        };
        ComPtr<ID3DBlob> mesh;
        if (!compile("sceneryVS","vs_4_0",mesh) || FAILED(d->CreateVertexShader(mesh->GetBufferPointer(),mesh->GetBufferSize(),nullptr,&meshVS))) return false;
        const D3D11_INPUT_ELEMENT_DESC fields[]={
            {"POSITION",0,DXGI_FORMAT_R32G32B32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"NORMAL",0,DXGI_FORMAT_R32G32B32_FLOAT,0,12,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,24,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"TEXCOORD",1,DXGI_FORMAT_R32_UINT,0,32,D3D11_INPUT_PER_VERTEX_DATA,0},
            {"COLOR",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,36,D3D11_INPUT_PER_VERTEX_DATA,0}
        };
        if (FAILED(d->CreateInputLayout(fields,5,mesh->GetBufferPointer(),mesh->GetBufferSize(),&layout))) return false;
        auto vs=[&](const char *entry,ComPtr<ID3D11VertexShader> &result) {
            ComPtr<ID3DBlob> code;
            return compile(entry,"vs_4_0",code) && SUCCEEDED(d->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&result));
        };
        auto ps=[&](const char *entry,ComPtr<ID3D11PixelShader> &result) {
            ComPtr<ID3DBlob> code;
            return compile(entry,"ps_4_0",code) && SUCCEEDED(d->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&result));
        };
        if (!vs("skyVS",skyVS) || !vs("snowVS",flakeVS) || !ps("sceneryPS",meshPS) || !ps("skyPS",skyPS) || !ps("snowPS",flakePS)) return false;
        D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_ANISOTROPIC;sampler.MaxAnisotropy=4;
        sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;
        sampler.ComparisonFunc=D3D11_COMPARISON_ALWAYS;sampler.MaxLOD=D3D11_FLOAT32_MAX;
        D3D11_BUFFER_DESC constant{};constant.ByteWidth=sizeof(LakeFrame);constant.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_BLEND_DESC blend{};auto &b=blend.RenderTarget[0];
        b.BlendEnable=TRUE;b.SrcBlend=D3D11_BLEND_SRC_ALPHA;b.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;b.BlendOp=D3D11_BLEND_OP_ADD;
        b.SrcBlendAlpha=D3D11_BLEND_ONE;b.DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA;b.BlendOpAlpha=D3D11_BLEND_OP_ADD;
        b.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
        D3D11_DEPTH_STENCIL_DESC depth{};depth.DepthEnable=TRUE;depth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(d->CreateSamplerState(&sampler,&wrap)) || FAILED(d->CreateBuffer(&constant,nullptr,&frameBuffer)) ||
            FAILED(d->CreateBlendState(&blend,&snowBlend)) || FAILED(d->CreateDepthStencilState(&depth,&transparentDepth))) return false;
        count=h.indices;
        return true;
    }
};
}

void draw_crystal_lake(ID3D11Device *device,ID3D11DeviceContext *ctx,const Nv2aSurface &surface,unsigned frame) {
    static WinterScene scene;
    static ID3D11Device *owner=nullptr;
    if (!camera.capture(frame)) return;
    if (owner!=device || !scene.count) {
        WinterScene next;
        if (!next.load(device,ctx)) {std::fprintf(stderr,"[LAKE] Failed to load the winter scene\n");return;}
        owner=device;scene=std::move(next);
        std::fprintf(stderr,"[LAKE] Loaded waterfront, native scene pass, %u triangles\n",scene.count/3);
    }
    static uint64_t previous=0;
    static unsigned previousFrame=~0u;
    static float seconds=0;
    if (frame!=previousFrame) {
        const uint64_t now=xbox_HostNowNs();
        if (previous) seconds+=float(std::min<uint64_t>(now-previous,100000000))*.000000001f;
        previous=now;previousFrame=frame;
    }
    LakeFrame uniforms{};
    uniforms.read(surface,seconds);
    ctx->UpdateSubresource(scene.frameBuffer.Get(),0,nullptr,&uniforms,0,0);
    ctx->VSSetConstantBuffers(1,1,scene.frameBuffer.GetAddressOf());
    ctx->PSSetConstantBuffers(1,1,scene.frameBuffer.GetAddressOf());
    ID3D11ShaderResourceView *textures[]={scene.sign.Get(),scene.material.Get(),scene.baked.Get(),scene.camp.Get()};
    ctx->PSSetShaderResources(0,4,textures);
    ctx->PSSetSamplers(1,1,scene.wrap.GetAddressOf());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(scene.skyVS.Get(),nullptr,0);
    ctx->PSSetShader(scene.skyPS.Get(),nullptr,0);
    ctx->Draw(3,0);
    ctx->IASetInputLayout(scene.layout.Get());
    const unsigned stride=40, offset=0;
    ctx->IASetVertexBuffers(0,1,scene.vertices.GetAddressOf(),&stride,&offset);
    ctx->IASetIndexBuffer(scene.indices.Get(),DXGI_FORMAT_R32_UINT,0);
    ctx->VSSetShader(scene.meshVS.Get(),nullptr,0);
    ctx->PSSetShader(scene.meshPS.Get(),nullptr,0);
    ctx->DrawIndexed(scene.count,0,0);
    ctx->IASetInputLayout(nullptr);
    ctx->OMSetDepthStencilState(scene.transparentDepth.Get(),0);
    ctx->OMSetBlendState(scene.snowBlend.Get(),nullptr,~0u);
    ctx->VSSetShader(scene.flakeVS.Get(),nullptr,0);
    ctx->PSSetShader(scene.flakePS.Get(),nullptr,0);
    ctx->DrawInstanced(6,15*15*7,0,0);
}
