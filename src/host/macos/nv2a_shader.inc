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
    uint fog, alphaFunc, alphaRef, combiners;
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
fragment float4 shadeSingle(Varyings v [[stage_in]], constant PixelState &p [[buffer(0)]],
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
    return result;
}

fragment float4 shade(Varyings v [[stage_in]], constant PixelState &p [[buffer(0)]],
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
    return result;
}
)msl"
