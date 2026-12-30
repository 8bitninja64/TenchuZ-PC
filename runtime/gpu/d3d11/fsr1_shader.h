#pragma once
// AMD FidelityFX Super Resolution 1 (ffx_fsr1.h) in plain HLSL: EASU, the edge-adaptive
// upscale, and RCAS, the sharpening that follows it. The filters are AMD's, on 32-bit floats,
// with loads clamped to the picture and guarded divisions; renderer.cpp puts this text before
// its presentation shader.
//
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

namespace tz::gpu {

inline constexpr const char* kFsr1Shader = R"(
float EasuLuma(float3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }

// One of the four pixels around the output position (weight w): its gradient and how much of
// an edge it is, from the plus shape a / b c d / e around it.
void EasuSet(inout float2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {
    float2 delta = float2(lD - lB, lE - lA);
    float2 steepest = float2(max(abs(lD - lC), abs(lC - lB)), max(abs(lE - lC), abs(lC - lA)));
    dir += delta * w;
    float2 edge = saturate(abs(delta) / max(steepest, 1e-5));
    len += dot(edge * edge, 1.0) * w;
}

// One of the twelve taps: a Lanczos-2 approximation, rotated and stretched along the edge.
void EasuTap(inout float3 sum, inout float weights, float2 offset, float2 dir, float2 len, float lob, float clp,
             float3 c) {
    float2 v = float2(offset.x * dir.x + offset.y * dir.y, offset.y * dir.x - offset.x * dir.y) * len;
    float d2 = min(dot(v, v), clp);
    float wB = 0.4 * d2 - 1.0, wA = lob * d2 - 1.0;
    float w = (1.5625 * wB * wB - 0.5625) * (wA * wA);
    sum += c * w;
    weights += w;
}

// position: in texels of the image, the center of the first one at 0.
float3 Easu(Texture2D image, float2 position, int2 size) {
    float2 base = floor(position), pp = position - base;
    int2 p = int2(base), last = size - 1;
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    float3 b = image.Load(int3(clamp(p + int2(0, -1), 0, last), 0)).rgb, c = image.Load(int3(clamp(p + int2(1, -1), 0, last), 0)).rgb;
    float3 e = image.Load(int3(clamp(p + int2(-1, 0), 0, last), 0)).rgb, f = image.Load(int3(clamp(p, 0, last), 0)).rgb;
    float3 g = image.Load(int3(clamp(p + int2(1, 0), 0, last), 0)).rgb, h = image.Load(int3(clamp(p + int2(2, 0), 0, last), 0)).rgb;
    float3 i = image.Load(int3(clamp(p + int2(-1, 1), 0, last), 0)).rgb, j = image.Load(int3(clamp(p + int2(0, 1), 0, last), 0)).rgb;
    float3 k = image.Load(int3(clamp(p + int2(1, 1), 0, last), 0)).rgb, l = image.Load(int3(clamp(p + int2(2, 1), 0, last), 0)).rgb;
    float3 n = image.Load(int3(clamp(p + int2(0, 2), 0, last), 0)).rgb, o = image.Load(int3(clamp(p + int2(1, 2), 0, last), 0)).rgb;
    float bL = EasuLuma(b), cL = EasuLuma(c), eL = EasuLuma(e), fL = EasuLuma(f), gL = EasuLuma(g), hL = EasuLuma(h);
    float iL = EasuLuma(i), jL = EasuLuma(j), kL = EasuLuma(k), lL = EasuLuma(l), nL = EasuLuma(n), oL = EasuLuma(o);
    float2 dir = 0.0;
    float len = 0.0;
    EasuSet(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    EasuSet(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    EasuSet(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    EasuSet(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);
    float square = dot(dir, dir);
    bool isFlat = square < 1.0 / 32768.0;
    dir = isFlat ? float2(1.0, 0.0) : dir * rsqrt(max(square, 1.0 / 32768.0));
    len = 0.5 * len;
    len *= len;
    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    float2 len2 = float2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + (0.21 - 0.5) * len, clp = 1.0 / lob;
    float3 sum = 0.0;
    float weights = 0.0;
    EasuTap(sum, weights, float2(0, -1) - pp, dir, len2, lob, clp, b);
    EasuTap(sum, weights, float2(1, -1) - pp, dir, len2, lob, clp, c);
    EasuTap(sum, weights, float2(-1, 1) - pp, dir, len2, lob, clp, i);
    EasuTap(sum, weights, float2(0, 1) - pp, dir, len2, lob, clp, j);
    EasuTap(sum, weights, float2(0, 0) - pp, dir, len2, lob, clp, f);
    EasuTap(sum, weights, float2(-1, 0) - pp, dir, len2, lob, clp, e);
    EasuTap(sum, weights, float2(1, 1) - pp, dir, len2, lob, clp, k);
    EasuTap(sum, weights, float2(2, 1) - pp, dir, len2, lob, clp, l);
    EasuTap(sum, weights, float2(2, 0) - pp, dir, len2, lob, clp, h);
    EasuTap(sum, weights, float2(1, 0) - pp, dir, len2, lob, clp, g);
    EasuTap(sum, weights, float2(1, 2) - pp, dir, len2, lob, clp, o);
    EasuTap(sum, weights, float2(0, 2) - pp, dir, len2, lob, clp, n);
    // No ringing: within the four nearest pixels.
    return clamp(sum / weights, min(min(f, g), min(j, k)), max(max(f, g), max(j, k)));
}

// bounds: the picture's first and last pixel in the image (outside lie the black bars).
float3 Rcas(Texture2D image, int2 p, int4 bounds, float strength) {
    float3 b = image.Load(int3(clamp(p + int2(0, -1), bounds.xy, bounds.zw), 0)).rgb;
    float3 d = image.Load(int3(clamp(p + int2(-1, 0), bounds.xy, bounds.zw), 0)).rgb;
    float3 e = image.Load(int3(clamp(p, bounds.xy, bounds.zw), 0)).rgb;
    float3 f = image.Load(int3(clamp(p + int2(1, 0), bounds.xy, bounds.zw), 0)).rgb;
    float3 h = image.Load(int3(clamp(p + int2(0, 1), bounds.xy, bounds.zw), 0)).rgb;
    float3 low = min(min(b, d), min(f, h)), high = max(max(b, d), max(f, h));
    // The strongest negative lobe that keeps every channel within 0 to 1.
    float3 hitMin = min(low, e) / max(4.0 * high, 1e-5);
    float3 hitMax = (1.0 - max(high, e)) / min(4.0 * low - 4.0, -1e-5);
    float3 lobes = max(-hitMin, hitMax);
    float lobe = max(-0.1875, min(max(lobes.r, max(lobes.g, lobes.b)), 0.0)) * strength;
    return saturate((lobe * (b + d + h + f) + e) / (4.0 * lobe + 1.0));
}
)";

}  // namespace tz::gpu
