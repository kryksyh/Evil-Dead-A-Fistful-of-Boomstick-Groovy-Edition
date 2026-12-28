// Compiled by Metal at startup. The guest supplies already-transformed vertices.
R"msl(
#include <metal_stdlib>
using namespace metal;

struct Vertex {
    packed_float4 pos;
    uint diffuse;
    packed_float2 uv;
    uint specular;
    packed_float4 tc[4];
    float fog;
};
struct Varyings {
    float4 position [[position]];
    float4 diffuse [[center_no_perspective]];
    float4 specular [[center_no_perspective]];
    float4 t0, t1, t2, t3;
    float fog [[center_no_perspective]];
};
float4 unpackColor(uint c) {
    return float4((c >> 16) & 255, (c >> 8) & 255, c & 255, c >> 24) / 255.f;
}
vertex Varyings transform(uint index [[vertex_id]], device const Vertex *vertices [[buffer(0)]],
                          constant float4 &scale [[buffer(1)]]) {
    device const Vertex &v = vertices[index];
    float4 p = v.pos;
    float w = p.w == 0.f ? 1.f : 1.f / p.w;
    Varyings o;
    o.position = float4(p.x * scale.x - 1.f, 1.f - p.y * scale.y, saturate(p.z * scale.z), 1.f) * w;
    o.position.x *= scale.w;
    o.diffuse = unpackColor(v.diffuse);
    o.specular = unpackColor(v.specular);
    o.t0 = v.tc[0]; o.t1 = v.tc[1]; o.t2 = v.tc[2]; o.t3 = v.tc[3];
    o.fog = v.fog;
    return o;
}

// Keep the register layout in sync with Nv2aCombiner and PixelState.
struct PixelState {
    uint rgbIn[8], alphaIn[8], rgbOut[8], alphaOut[8], factor0[8], factor1[8];
    uint final0, final1, finalC0, finalC1, control, program;
    uint fog, alphaFunc, alphaRef, combiners, enhance, finish;
};

float4 readStage(uint mode, texture2d<float> tex, sampler smp, float4 q) {
    if (mode == 0) return float4(0, 0, 0, 1);
    if (mode == 4) return q;
    if (mode == 5) {
        if (any(q < 0.f)) discard_fragment();
        return 0.f;
    }
    return tex.sample(smp, q.xy / (q.w == 0.f ? 1.f : q.w));
}

float3 mapped(float3 value, uint code) {
    float3 positive = max(value, 0.f);
    switch ((code >> 5) & 7) {
        case 0: return positive;
        case 1: return 1.f - saturate(value);
        case 2: return 2.f * positive - 1.f;
        case 3: return 1.f - 2.f * positive;
        case 4: return positive - .5f;
        case 5: return .5f - positive;
        case 6: return value;
        default: return -value;
    }
}
float3 rgb(thread const float4 *reg, uint code) {
    float4 v = reg[code & 15];
    return mapped((code & 16) ? v.aaa : v.rgb, code);
}
float alpha(thread const float4 *reg, uint code) {
    float4 v = reg[code & 15];
    return mapped((code & 16) ? v.aaa : v.bbb, code).x;
}
float3 scaled(float3 x, uint flags) {
    switch (flags & 56) {
        case 8:  x -= .5f; break;
        case 16: x *= 2.f; break;
        case 24: x = 2.f * x - 1.f; break;
        case 32: x *= 4.f; break;
        case 48: x *= .5f; break;
    }
    return clamp(x, -1.f, 1.f);
}
bool alphaPass(uint fn, uint a, uint ref) {
    switch (fn) {
        case 0x200: return false;
        case 0x201: return a < ref;
        case 0x202: return a == ref;
        case 0x203: return a <= ref;
        case 0x204: return a > ref;
        case 0x205: return a != ref;
        case 0x206: return a >= ref;
        default: return true;
    }
}

// Single-stage title materials do not need the 16-register interpreter.
// Same layout as lighting::Rig, with the grid of one-based indices appended.
struct Fixture { float4 positionRadius, colorCone; };
struct Rig {
    Fixture lights[255];
    float4 ambient, key, direction, mist, effects, grid;
    uchar cells[96*96][16];
};
struct Camera { float4 right, up, forward, raster, depth; };
float4 finishSurface(float4 result, float4 position, constant PixelState &p,
                     constant Camera &cam, device const Rig &rig, texture2d<float> previous) {
    if (!p.enhance && !p.finish) return result;
    float2 uv = position.xy * float2(cam.raster.x, -cam.raster.y) * .5f;
    float2 ndc = position.xy * cam.raster.xy + cam.raster.zw;
    float3 eye = float3(cam.right.w, cam.up.w, cam.forward.w);
    float3 ray = cam.forward.xyz + cam.right.xyz * ndc.x + cam.up.xyz * ndc.y;
    float3 point = eye + ray / max(.000001f, position.w);
    float3 n = cross(dfdx(point), dfdy(point));
    n *= rsqrt(max(dot(n,n), 1.e-20f));
    float3 view = -normalize(ray);
    if (dot(n, view) < 0.f) n = -n;
    if (p.enhance) {
        float3 light = rig.ambient.rgb + rig.ambient.w * n.y +
            rig.key.rgb * saturate(dot(n,rig.direction.xyz));
        int2 cell = int2(floor((point.xz - rig.grid.xy) * rig.grid.z));
        if (all(cell >= 0) && all(cell < 96)) {
            for (int i=0; i<16; ++i) {
                uint id = rig.cells[cell.y*96 + cell.x][i];
                if (!id) break;
                Fixture lamp = rig.lights[id-1];
                float3 delta = lamp.positionRadius.xyz - point;
                float d2 = max(dot(delta,delta), .0001f);
                float attenuation = saturate(1.f - d2 / (lamp.positionRadius.w * lamp.positionRadius.w));
                float3 l = delta * rsqrt(d2);
                float cone = mix(1.f, saturate(l.y * 1.6f), saturate(lamp.colorCone.w));
                light += lamp.colorCone.rgb * cone * attenuation * attenuation * (.25f + .75f*saturate(dot(n,l)));
            }
        }
        result.rgb *= light;
        result.rgb = mix(result.rgb, rig.mist.rgb, rig.mist.w * saturate(length(eye-point)/400.f));
    }
    if (p.finish) {
        constexpr sampler env(filter::linear, address::clamp_to_edge);
        float3 reflected = reflect(-view, n);
        float2 shift = float2(dot(reflected,cam.right.xyz), -dot(reflected,cam.up.xyz));
        float3 mirror = previous.sample(env, clamp(uv + .26f * shift,.01f,.99f)).rgb;
        float fresnel = powr(saturate(1.f-dot(n,view)), 4.f);
        float shine = p.finish >= 5 ? .34f : .15f;
        float3 tint = p.finish == 6 || p.finish == 9 ? float3(1.f,.81f,.43f) : float3(1.f);
        result.rgb = mix(result.rgb, mirror * tint, shine * (.45f + .55f*fresnel));
        result.rgb += tint * shine * powr(saturate(dot(reflected, float3(-.4f,.8f,.44f))), 24.f);
    }
    return result;
}

fragment float4 shadeSingle(Varyings v [[stage_in]], constant PixelState &p [[buffer(0)]],
                      constant Camera &cam [[buffer(1)]], device const Rig &rig [[buffer(2)]],
                      texture2d<float> previous [[texture(4)]],
                            texture2d<float> image [[texture(0)]], sampler smp [[sampler(0)]]) {
    float4 texel = p.program ? readStage(1, image, smp, v.t0) : float4(1.f);
    float4 result;
    if (!p.combiners) {
        result = v.diffuse * texel;
    } else if (p.final0 == 12) {
        result = float4(texel.rgb, v.diffuse.a);
    } else {
        float4 tint = p.rgbIn[0] == 0xc8c40000 ? v.diffuse : unpackColor(p.factor0[0]);
        result = texel * tint;
        result.rgb += v.specular.rgb;
    }
    result = saturate(result);
    if (!alphaPass(p.alphaFunc, uint(result.a * 255.f + .5f), p.alphaRef)) discard_fragment();
    return finishSurface(result,v.position,p,cam,rig,previous);
}

fragment float4 shade(Varyings v [[stage_in]], constant PixelState &p [[buffer(0)]],
                      constant Camera &cam [[buffer(1)]], device const Rig &rig [[buffer(2)]],
                      texture2d<float> previous [[texture(4)]],
                      array<texture2d<float>, 4> images [[texture(0)]],
                      array<sampler, 4> filters [[sampler(0)]]) {
    float4 r[16] = {};
    r[3] = float4(unpackColor(p.fog).rgb, v.fog);
    r[4] = v.diffuse;
    r[5] = v.specular;
    r[8] = readStage(p.program & 31, images[0], filters[0], v.t0);
    r[9] = readStage((p.program >> 5) & 31, images[1], filters[1], v.t1);
    r[10] = readStage((p.program >> 10) & 31, images[2], filters[2], v.t2);
    r[11] = readStage((p.program >> 15) & 31, images[3], filters[3], v.t3);
    r[12].a = (p.program & 31) ? r[8].a : 1.f;
    for (uint i = 0; i < min(8u, p.control & 255); ++i) {
        uint c = p.rgbIn[i], a = p.alphaIn[i], o = p.rgbOut[i], ao = p.alphaOut[i];
        uint f = o >> 12, af = ao >> 12;
        r[1] = unpackColor(p.factor0[(p.control & 0x1000) ? i : 0]);
        r[2] = unpackColor(p.factor1[(p.control & 0x10000) ? i : 0]);
        bool mux = (p.control & 256) ? r[12].a >= .5f : (int(r[12].a * 255.f) & 1) != 0;
        float3 A = rgb(r, c >> 24), B = rgb(r, c >> 16), C = rgb(r, c >> 8), D = rgb(r, c);
        float3 ab = (f & 2) ? float3(dot(A, B)) : A * B;
        float3 cd = (f & 1) ? float3(dot(C, D)) : C * D;
        float3 sum = scaled((f & 4) ? (mux ? cd : ab) : ab + cd, f);
        float x = alpha(r, a >> 24) * alpha(r, a >> 16);
        float y = alpha(r, a >> 8) * alpha(r, a);
        float z = scaled(float3((af & 4) ? (mux ? y : x) : x + y), af).x;
        ab = scaled(ab, f);
        cd = scaled(cd, f);
        uint k = (o >> 4) & 15;
        if (k) { r[k].rgb = ab; if (f & 128) r[k].a = ab.b; }
        k = o & 15;
        if (k) { r[k].rgb = cd; if (f & 64) r[k].a = cd.b; }
        k = (o >> 8) & 15; if (k) r[k].rgb = sum;
        k = (ao >> 4) & 15; if (k) r[k].a = scaled(float3(x), af).x;
        k = ao & 15; if (k) r[k].a = scaled(float3(y), af).x;
        k = (ao >> 8) & 15; if (k) r[k].a = z;
    }
    float4 result = r[12];
    if (!p.combiners) {
        result = (p.program & 31) ? v.diffuse * r[8] : v.diffuse;
    } else if (p.final0 || p.final1) {
        uint c = p.final0, a = p.final1;
        r[1] = unpackColor(p.finalC0);
        r[2] = unpackColor(p.finalC1);
        r[14].rgb = ((a & 64) ? 1.f - r[5].rgb : r[5].rgb) +
                    ((a & 32) ? 1.f - r[12].rgb : r[12].rgb);
        if (a & 128) r[14].rgb = saturate(r[14].rgb);
        r[15].rgb = rgb(r, a >> 24) * rgb(r, a >> 16);
        result = float4(mix(rgb(r, c >> 8), rgb(r, c >> 16), rgb(r, c >> 24)) + rgb(r, c), alpha(r, a >> 8));
    }
    result = saturate(result);
    if (!alphaPass(p.alphaFunc, uint(result.a * 255.f + .5f), p.alphaRef)) discard_fragment();
    return finishSurface(result,v.position,p,cam,rig,previous);
}

struct Screen { float4 position [[position]]; float2 uv; };
vertex Screen screenTriangle(uint id [[vertex_id]]) {
    float2 uv = float2((id << 1) & 2, id & 2);
    return {float4(uv * float2(2,-2) + float2(-1,1), 0, 1), uv};
}
float luma(float3 c) { return dot(c,float3(.299f,.587f,.114f)); }
fragment float4 resolve(Screen s [[stage_in]], texture2d<float> src [[texture(0)]],
                        constant uint &aa [[buffer(0)]]) {
    constexpr sampler linearClamp(filter::linear, address::clamp_to_edge);
    float4 center=src.sample(linearClamp,s.uv);
    if (!aa) return center;
    float2 stepUV=1.f/float2(src.get_width(),src.get_height());
    float nw=luma(src.sample(linearClamp,s.uv-stepUV).rgb);
    float ne=luma(src.sample(linearClamp,s.uv+float2(stepUV.x,-stepUV.y)).rgb);
    float sw=luma(src.sample(linearClamp,s.uv+float2(-stepUV.x,stepUV.y)).rgb);
    float se=luma(src.sample(linearClamp,s.uv+stepUV).rgb);
    float mid=luma(center.rgb);
    float lo=min(mid,min(min(nw,ne),min(sw,se))), hi=max(mid,max(max(nw,ne),max(sw,se)));
    if (hi-lo<max(.0312f,hi*.125f)) return center;
    float2 dir=float2(sw+se-nw-ne,nw+sw-ne-se);
    float reduce=max((nw+ne+sw+se)*.03125f,.0078125f);
    dir=clamp(dir/(min(abs(dir.x),abs(dir.y))+reduce),-8.f,8.f)*stepUV;
    float3 a=.5f*(src.sample(linearClamp,s.uv-dir/6.f).rgb+src.sample(linearClamp,s.uv+dir/6.f).rgb);
    float3 b=.5f*a+.25f*(src.sample(linearClamp,s.uv-dir*.5f).rgb+src.sample(linearClamp,s.uv+dir*.5f).rgb);
    return float4(luma(b)<lo || luma(b)>hi ? a : b,center.a);
}

// Reconstruct disc sprites in premultiplied space so transparent borders stay clean.
kernel void enlarge(texture2d<float, access::read> src [[texture(0)]],
                    texture2d<float, access::write> dest [[texture(1)]], uint2 pos [[thread_position_in_grid]]) {
    if (pos.x>=dest.get_width() || pos.y>=dest.get_height()) return;
    float2 p=(float2(pos)+.5f)*.5f-.5f;
    int2 origin=int2(floor(p)), hi=int2(src.get_width(),src.get_height())-1;
    float2 t=fract(p), t2=t*t, t3=t2*t;
    float2 weights[4]={t2-.5f*(t+t3),1.f-2.5f*t2+1.5f*t3,.5f*t+2.f*t2-1.5f*t3,.5f*(t3-t2)};
    float4 sum=0;
    for (int y=0;y<4;++y) for (int x=0;x<4;++x) {
        float4 texel=src.read(uint2(clamp(origin+int2(x,y)-1,int2(0),hi)));
        sum += float4(texel.rgb*texel.a,texel.a) * weights[x].x * weights[y].y;
    }
    dest.write(float4(sum.rgb/max(.001f,sum.a),sum.a),pos);
}
)msl"
