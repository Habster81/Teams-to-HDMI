// Teams-to-HDMIOutput-Tool - pixel shader that converts the raw frames of the virtual device
// Copyright (c) 2026 Reto Haberthuer
// SPDX-License-Identifier: LicenseRef-TeamsToHdmiOutput
#pragma once

namespace thdmi {

// The frame is uploaded unchanged (one 32 bit word per texel) and decoded here: UYVY (U Y0 V Y1), v210
// (6 pixels in 4 words), BGRA, ARGB. BT.709 video levels, same factors as Convert.cpp. Bilinear scaling
// on the decoded pixels. The CPU path uploads BGRA (fmt 3) and uses the same shader.
inline const char* const kOutputShader = R"(
cbuffer Params : register(b0) { float2 uvScale; float2 uvOffset; uint fmt; uint cw; uint ch; uint pad; };
Texture2D<uint> tex : register(t0);
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut vs(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = p * uvScale + uvOffset;
    return o;
}
float3 yuv(float y, float u, float v) {
    float Y = (298.0 / 256.0) * (y - 16.0);
    u -= 128.0; v -= 128.0;
    return saturate(float3(Y + (459.0 / 256.0) * v, Y - (55.0 / 256.0) * u - (136.0 / 256.0) * v,
                           Y + (541.0 / 256.0) * u) / 255.0);
}
uint word(int x, int y) { return tex.Load(int3(x, y, 0)); }
float3 rgbAt(int2 p) {
    p = clamp(p, int2(0, 0), int2(int(cw) - 1, int(ch) - 1));
    float3 rgb; // one return path (the compiler warns about early returns)
    if (fmt == 1) {
        uint t = word(p.x >> 1, p.y);
        uint y = (p.x & 1) ? (t >> 24) : ((t >> 8) & 255u);
        rgb = yuv(float(y), float(t & 255u), float((t >> 16) & 255u));
    } else if (fmt == 2) {
        uint px = uint(p.x), g = px / 6u, k = px - g * 6u; // unsigned: fast division
        int b = int(g * 4u);
        uint w0 = word(b, p.y), w1 = word(b + 1, p.y), w2 = word(b + 2, p.y), w3 = word(b + 3, p.y);
        uint y = k == 0 ? (w0 >> 10) : k == 1 ? w1 : k == 2 ? (w1 >> 20) : k == 3 ? (w2 >> 10) : k == 4 ? w3 : (w3 >> 20);
        uint c = k >> 1;
        uint u = c == 0 ? w0 : c == 1 ? (w1 >> 10) : (w2 >> 20);
        uint v = c == 0 ? (w0 >> 20) : c == 1 ? w2 : (w3 >> 10);
        rgb = yuv(float(y & 1023u) * 0.25, float(u & 1023u) * 0.25, float(v & 1023u) * 0.25);
    } else {
        uint t = word(p.x, p.y);
        if (fmt == 4) // ARGB bytes: A R G B
            rgb = float3(float((t >> 8) & 255u), float((t >> 16) & 255u), float(t >> 24)) / 255.0;
        else // BGRA
            rgb = float3(float((t >> 16) & 255u), float((t >> 8) & 255u), float(t & 255u)) / 255.0;
    }
    return rgb;
}
float4 ps(VSOut i) : SV_Target {
    float2 p = i.uv * float2(float(cw), float(ch)) - 0.5;
    float2 f = frac(p);
    int2 b = int2(floor(p));
    float3 top = lerp(rgbAt(b), rgbAt(b + int2(1, 0)), f.x);
    float3 bottom = lerp(rgbAt(b + int2(0, 1)), rgbAt(b + int2(1, 1)), f.x);
    return float4(lerp(top, bottom, f.y), 1);
}
)";

} // namespace thdmi
