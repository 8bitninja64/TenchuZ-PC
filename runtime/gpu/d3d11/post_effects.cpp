#include "gpu/d3d11/post_effects.h"
#include "kernel/kernel.h"
#include "host/overlay.h"
#include "host/impact_focus.h"
#include "host/stage_ground.h"
#include "host/settings.h"
#include "host/aspect.h"
#include "third_party/smaa/AreaTex.h"
#include "third_party/smaa/SearchTex.h"
#include "smaa_shader.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>

namespace tz::gpu {
namespace {

template <typename T> void release(T*& object) {
    if (object) object->Release();
    object = nullptr;
}

// Layout of cbuffer PostFx below.
struct PostConstants {
    float ndcToViewMul[2], ndcToViewAdd[2];
    float projA, projB, depthScale, depthOffset;
    float texel[2], radius, projScale;
    float falloffMul, falloffAdd, strength, maxDistance;
    float sharpness;
    uint32_t debugView;
    int32_t blurStep[2];
    int32_t boxSize;
    float indirectStrength;
    float boxWidth;
    float focus;
    float player[3], rim;
    float playerUp[3], rimWidth;
    float focusCenter[2], unused[2];
    float other[3], otherNear;
};
static_assert(sizeof(PostConstants) == 160, "PostFx layout");

// Occlusion fades out toward this view depth (game units, about centimeters): fog
// covers distant surfaces, and their occlusion radius is a pixel or less anyway.
constexpr float kMaxDistance = 8000.0f;
// Experimental indirect light: bounced light relative to the surface's own color.
constexpr float kIndirectStrength = 3.0f;
// The rim light's width on the player, in game units.
constexpr float kRimWidth = 3.0f;

// All passes draw one full-screen triangle. View space is the projection's: x right,
// y up, z (= clip w) forward, reconstructed from uv (y down) and the view depth.
const char* kPostShader = R"(
cbuffer PostFx : register(b0) {
    float2 ndcToViewMul;   // view xy at z = 1: uv * ndcToViewMul + ndcToViewAdd
    float2 ndcToViewAdd;
    float projA, projB;    // z_ndc = projA + projB / z
    float depthScale, depthOffset;  // stored depth = depthScale * z_ndc + depthOffset
    float2 texel;          // 1 / size of the target being drawn
    float radius;          // occlusion radius in game units
    float projScale;       // half-res pixels per game unit at z = 1
    float falloffMul, falloffAdd;  // occluder weight over the outer part of the radius
    float strength;        // occlusion exponent; 0 = no occlusion
    float maxDistance;     // occlusion fades out toward this depth
    float sharpness;       // CAS sharpness 0-1; negative = no sharpening
    uint debugView;        // 1: the occlusion alone (TENCHU_TRACE=aoview)
    int2 blurStep;         // (1, 0) or (0, 1)
    int boxSize;           // stable bloom: source texels per target texel vertically
    float indirectStrength;  // experimental bounce light; 0 = off
    float boxWidth;        // stable bloom: source texels per target texel horizontally (ultrawide: wider)
    float focus;           // impact focus, 0-1
    float3 player;         // the player's feet in view space
    float rim;             // rim light strength, 0 = off
    float3 playerUp;       // the world's up axis in view space
    float rimWidth;        // pixels at view depth 1
    float2 focusCenter;    // uv
    float2 unused;
    float3 other;          // the feet of the character closest to the player
    float otherNear;       // 1 = there is one
};
SamplerState pointClamp : register(s0);
static const float PI = 3.14159265, HALF_PI = 1.57079633;

float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

// Inverse of Float20e4AsUnorm (xenos_backend.cpp): the 24 bits are a 20e4 float.
float DecodeDepth(float stored) {
    uint bits = uint(stored * 16777215.0 + 0.5), e = bits >> 20, m = bits & 0xFFFFFu;
    return e == 0 ? float(m) * exp2(-34.0) : (1.0 + float(m) * exp2(-20.0)) * exp2(float(e) - 15.0);
}
float ViewZ(float stored) {
    float zNdc = (DecodeDepth(stored) - depthOffset) / depthScale;
    return zNdc >= 1.0 ? 1e9 : projB / (zNdc - projA);  // the far plane and the cleared sky
}
float3 ViewPosition(float2 uv, float z) { return float3((uv * ndcToViewMul + ndcToViewAdd) * z, z); }

// ---- 1. View depth at half resolution, at the center of each 2x2 block: on a continuous
// surface the harmonic mean (1/z is linear on planes, so flat surfaces stay flat and do
// not occlude themselves), across an edge the nearest depth.
Texture2D<float> depthIn : register(t0);
float prepass(float4 position : SV_Position) : SV_Target {
    uint width, height;
    depthIn.GetDimensions(width, height);
    int2 p = int2(position.xy) * 2, last = int2(width, height) - 1;
    float4 z = float4(ViewZ(depthIn.Load(int3(min(p, last), 0))), ViewZ(depthIn.Load(int3(min(p + int2(1, 0), last), 0))),
                      ViewZ(depthIn.Load(int3(min(p + int2(0, 1), last), 0))), ViewZ(depthIn.Load(int3(min(p + 1, last), 0))));
    float nearest = min(min(z.x, z.y), min(z.z, z.w)), farthest = max(max(z.x, z.y), max(z.z, z.w));
    return farthest - nearest < 0.05 * nearest ? 4.0 / dot(1.0 / z, 1.0) : nearest;
}

// ---- 2. Ground-truth ambient occlusion (Jimenez et al. 2016), simplified from XeGTAO:
// in each slice through the view vector, the highest horizon on either side bounds the
// visible arc, which is integrated against the normal's cosine. Output: visibility
// (1 = open) and the view depth for the depth-aware passes. With indirect light
// (experimental), the samples that raise a horizon also bounce their color as rendered
// toward this pixel, by the arc they newly cover and the cosine at its normal.
#define SLICES 3
#define STEPS 4
Texture2D<float> viewDepth : register(t0);
Texture2D sceneColor : register(t1);  // indirect light
SamplerState linearClamp : register(s1);
float3 Linear(float3 color) { return pow(saturate(color), 2.2); }
float FastAcos(float x) {
    float a = min(abs(x), 1.0);  // rounding can leave dot products of unit vectors just above 1
    float r = (-0.156583 * a + HALF_PI) * sqrt(1.0 - a);
    return x >= 0 ? r : PI - r;
}
// Interleaved gradient noise (Jimenez): an even per-pixel rotation the blur averages out.
float IGN(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }
float3 SamplePosition(float2 uv) { return ViewPosition(uv, viewDepth.SampleLevel(pointClamp, uv, 0)); }
float2 Occlusion(float2 position, bool withIndirect, out float3 indirect) {
    indirect = 0.0;
    float2 uv = position * texel;
    float3 P = SamplePosition(uv);
    if (P.z >= maxDistance) return float2(1.0, min(P.z, 65000.0));
    // The normal from the neighbors on the side with the smaller depth step (no normals
    // across silhouettes).
    float3 l = SamplePosition(uv - float2(texel.x, 0)), r = SamplePosition(uv + float2(texel.x, 0));
    float3 t = SamplePosition(uv - float2(0, texel.y)), b = SamplePosition(uv + float2(0, texel.y));
    float3 dx = abs(r.z - P.z) < abs(P.z - l.z) ? r - P : P - l;
    float3 dy = abs(b.z - P.z) < abs(P.z - t.z) ? b - P : P - t;
    float3 V = normalize(-P), normal = cross(dx, dy);
    float3 N = dot(normal, normal) > 0.0 ? normalize(normal) : V;
    if (dot(N, V) < 0.0) N = -N;
    float screenRadius = radius * projScale / P.z;  // half-res pixels
    if (screenRadius < 1.0) return float2(1.0, P.z);
    float minStep = 1.3 / screenRadius;             // the nearest samples stay off this pixel
    float noiseSlice = IGN(position), noiseStep = IGN(position + float2(17.0, 59.0));
    float visibility = 0.0;
    [unroll] for (int s = 0; s < SLICES; ++s) {
        float phi = (s + noiseSlice) * (PI / SLICES);
        float3 direction = float3(cos(phi), sin(phi), 0.0);
        float2 omega = float2(direction.x, -direction.y) * screenRadius;  // pixels; screen y points down
        float3 ortho = direction - dot(direction, V) * V;
        float3 axis = normalize(cross(ortho, V));
        float3 projectedN = N - axis * dot(N, axis);
        float projectedLength = length(projectedN) + 1e-5;
        float cosN = saturate(dot(projectedN, V) / projectedLength);
        float n = sign(dot(ortho, projectedN)) * FastAcos(cosN);
        float low0 = cos(n + HALF_PI), low1 = cos(n - HALF_PI);
        float horizon0 = low0, horizon1 = low1;
        [unroll] for (int j = 0; j < STEPS; ++j) {
            float k = (j + frac(noiseStep + (s + j * SLICES) * 0.618034)) / STEPS;
            // Denser near the pixel; whole pixels, so samples hit texel centers.
            float2 offset = round(omega * (k * k + minStep)) * texel;
            float3 d0 = SamplePosition(uv + offset) - P, d1 = SamplePosition(uv - offset) - P;
            float l0 = max(length(d0), 1e-4), l1 = max(length(d1), 1e-4);
            float c0 = lerp(low0, dot(d0 / l0, V), saturate(l0 * falloffMul + falloffAdd));
            float c1 = lerp(low1, dot(d1 / l1, V), saturate(l1 * falloffMul + falloffAdd));
            if (withIndirect) {
                indirect += Linear(sceneColor.SampleLevel(linearClamp, uv + offset, 0).rgb) *
                            (max(c0 - horizon0, 0.0) * saturate(dot(N, d0 / l0)));
                indirect += Linear(sceneColor.SampleLevel(linearClamp, uv - offset, 0).rgb) *
                            (max(c1 - horizon1, 0.0) * saturate(dot(N, d1 / l1)));
            }
            horizon0 = max(horizon0, c0);
            horizon1 = max(horizon1, c1);
        }
        float h0 = n + clamp(-FastAcos(horizon1) - n, -HALF_PI, HALF_PI);
        float h1 = n + clamp(FastAcos(horizon0) - n, -HALF_PI, HALF_PI);
        float sinN = sin(n);
        visibility += lerp(projectedLength, 1.0, 0.05) *
                      (2.0 * cosN + 2.0 * (h0 + h1) * sinN - cos(2.0 * h0 - n) - cos(2.0 * h1 - n)) * 0.25;
    }
    visibility = isnan(visibility) ? 1.0 : saturate(visibility / SLICES);  // never a black pixel
    // Fades in over the first pixels of radius (distant surfaces). A side's horizon rises by
    // at most 2 (in cosine): the bounce is the covered fraction, averaged over both sides.
    float fadeIn = saturate(screenRadius - 1.0);
    if (withIndirect) indirect = any(isnan(indirect)) ? 0.0 : indirect * (fadeIn / (4.0 * SLICES));
    return float2(lerp(1.0, visibility, fadeIn), P.z);
}
float2 gtao(float4 position : SV_Position) : SV_Target {
    float3 unused;
    return Occlusion(position.xy, false, unused);
}
struct OcclusionOutput {
    float2 occlusion : SV_Target0;
    float4 indirect : SV_Target1;
};
OcclusionOutput gtaoIndirect(float4 position : SV_Position) {
    OcclusionOutput output;
    float3 indirect;
    output.occlusion = Occlusion(position.xy, true, indirect);
    output.indirect = float4(indirect, 0.0);
    return output;
}

// ---- 3. Depth-aware blur of the occlusion (and indirect light) along one axis (texels
// outside the target load as depth 0 and get no weight).
Texture2D<float2> occlusionIn : register(t0);
Texture2D<float4> indirectIn : register(t1);
float2 Blur(int2 p, bool withIndirect, out float3 indirect) {
    float2 center = occlusionIn.Load(int3(p, 0));
    float sum = center.x, weights = 1.0;
    indirect = withIndirect ? indirectIn.Load(int3(p, 0)).rgb : 0.0;
    [unroll] for (int i = -3; i <= 3; ++i) {
        if (i == 0) continue;
        float2 s = occlusionIn.Load(int3(p + blurStep * i, 0));
        float w = exp2(-0.15 * i * i) * saturate(1.0 - abs(s.y - center.y) / (0.05 * abs(i) * center.y));
        sum += s.x * w;
        if (withIndirect) indirect += indirectIn.Load(int3(p + blurStep * i, 0)).rgb * w;
        weights += w;
    }
    indirect /= weights;
    return float2(sum / weights, center.y);
}
float2 blur(float4 position : SV_Position) : SV_Target {
    float3 unused;
    return Blur(int2(position.xy), false, unused);
}
OcclusionOutput blurIndirect(float4 position : SV_Position) {
    OcclusionOutput output;
    float3 indirect;
    output.occlusion = Blur(int2(position.xy), true, indirect);
    output.indirect = float4(indirect, 0.0);
    return output;
}

// ---- 4. Full resolution: sharpening, then the occlusion, upsampled by depth.
Texture2D scene : register(t0);
Texture2D<float> depthFull : register(t1);
Texture2D<float2> occlusion : register(t2);
Texture2D<float4> indirectLight : register(t3);
float3 SceneAt(int2 p, int2 last) { return scene.Load(int3(clamp(p, 0, last), 0)).rgb; }
// AMD FidelityFX CAS (MIT), without scaling: a 5-tap sharpen whose strength follows the
// local contrast (soft minimum and maximum of the 3x3 neighborhood), so edges do not ring.
float3 Cas(int2 p, int2 last) {
    float3 a = SceneAt(p + int2(-1, -1), last), b = SceneAt(p + int2(0, -1), last), c = SceneAt(p + int2(1, -1), last);
    float3 d = SceneAt(p + int2(-1, 0), last), e = SceneAt(p, last), f = SceneAt(p + int2(1, 0), last);
    float3 g = SceneAt(p + int2(-1, 1), last), h = SceneAt(p + int2(0, 1), last), i = SceneAt(p + int2(1, 1), last);
    float3 mn = min(min(min(d, e), min(f, b)), h);
    mn += min(mn, min(min(a, c), min(g, i)));
    float3 mx = max(max(max(d, e), max(f, b)), h);
    mx += max(mx, max(max(a, c), max(g, i)));
    float3 amplitude = sqrt(saturate(min(mn, 2.0 - mx) / max(mx, 1e-4)));
    float3 w = amplitude * (-1.0 / lerp(8.0, 5.0, sharpness));
    return saturate((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w));
}
// Rim light on the player's ninja: pixels near the player's axis whose neighbor above or beside lies well
// behind them. It lifts the surface's own color, with a little moonlight for black cloth.
float3 Rim(float3 color, int2 p, int2 last, float2 uv, float z) {
    float3 offset = ViewPosition(uv, z) - player;
    float height = dot(offset, playerUp), side = length(offset - height * playerUp);
    float3 fromOther = ViewPosition(uv, z) - other;
    if (otherNear > 0.0 && length(fromOther - dot(fromOther, playerUp) * playerUp) < side) return color;  // theirs
    float inside = saturate((85.0 - side) / 25.0) * saturate((height - 5.0) / 20.0) * saturate((230.0 - height) / 20.0);
    if (inside <= 0.0) return color;
    float width = max(rimWidth / z, 1.0), sum = 0.0, weights = 0.0;
    [unroll] for (int i = 0; i <= 6; ++i) {
        float angle = i * (PI / 6.0), weight = 0.4 + 0.6 * sin(angle);
        [unroll] for (int j = 1; j <= 3; ++j) {
            int2 q = clamp(p + int2(round(float2(cos(angle), -sin(angle)) * (width * j / 3.0))), 0, last);
            sum += weight * saturate((ViewZ(depthFull.Load(int3(q, 0))) - z - 30.0) / 30.0);
            weights += weight;
        }
    }
    float light = saturate(2.0 * sum / weights) * inside * rim;
    float3 c = pow(saturate(color), 2.2);
    return pow(saturate(c * (1.0 + 2.5 * light) + float3(0.022, 0.028, 0.042) * light), 1.0 / 2.2);
}
// Impact focus: a short blur along the lines to the player, growing towards the borders, which darken a little.
float3 Focus(float3 color, float2 uv, float aspect) {
    float2 way = focusCenter - uv;
    float reach = smoothstep(0.12, 0.75, length(way * float2(aspect, 1.0))) * focus;
    float3 sum = color;
    [unroll] for (int i = 1; i < 10; ++i) sum += scene.SampleLevel(linearClamp, uv + way * (0.07 * reach * i / 9.0), 0).rgb;
    return lerp(color, sum / 10.0, saturate(reach * 8.0)) * (1.0 - 0.2 * reach);
}
float4 apply(float4 position : SV_Position) : SV_Target {
    uint width, height;
    scene.GetDimensions(width, height);
    int2 p = int2(position.xy), last = int2(width, height) - 1;
    float4 color = scene.Load(int3(p, 0));  // alpha stays exactly as resolved
    if (sharpness >= 0.0) color.rgb = Cas(p, last);
    if (strength > 0.0) {
        float z = ViewZ(depthFull.Load(int3(p, 0)));
        float2 uv = position.xy * texel;
        float4 open = occlusion.GatherRed(pointClamp, uv), depths = occlusion.GatherGreen(pointClamp, uv);
        float4 weights = 1.0 / (1e-3 + abs(depths - z) / z);
        float visibility = max(dot(open, weights) / dot(weights, 1.0), 0.03);
        float fade = saturate((maxDistance - z) / (0.25 * maxDistance));                 // fog, far distance
        float protect = 1.0 - smoothstep(0.7, 1.0, max(color.r, max(color.g, color.b)));  // lamps, fire, sky
        // The occlusion is linear light, the scene gamma 2.2.
        float shade = pow(visibility, strength * fade * protect / 2.2);
        float3 shaded = color.rgb * shade;
        if (indirectStrength > 0.0) {
            // Bounced light, tinted by this surface's own color (the only stand-in for its albedo).
            float3 bounce = float3(dot(indirectLight.GatherRed(pointClamp, uv), weights),
                                   dot(indirectLight.GatherGreen(pointClamp, uv), weights),
                                   dot(indirectLight.GatherBlue(pointClamp, uv), weights)) / dot(weights, 1.0);
            shaded = pow(max(Linear(shaded) * (1.0 + bounce * (indirectStrength * fade)), 0.0), 1.0 / 2.2);
        }
        color.rgb = debugView ? shade.xxx : shaded;
    }
    if (rim > 0.0) color.rgb = Rim(color.rgb, p, last, position.xy * texel, ViewZ(depthFull.Load(int3(p, 0))));
    if (focus > 0.0) color.rgb = Focus(color.rgb, position.xy * texel, float(width) / float(height));
    return color;
}

// ---- Stable bloom: the average of each boxWidth x boxSize block (one guest texel; ultrawide
// pictures are rendered wider, so boxWidth may be fractional: the block's columns are rounded).
Texture2D boxIn : register(t0);
float4 downsample(float4 position : SV_Position) : SV_Target {
    int2 p = int2(int(floor(floor(position.x) * boxWidth + 0.5)), int(position.y) * boxSize);
    int columns = max(1, int(floor((floor(position.x) + 1.0) * boxWidth + 0.5)) - p.x);
    float4 sum = 0.0;
    for (int y = 0; y < boxSize; ++y)
        for (int x = 0; x < columns; ++x) sum += boxIn.Load(int3(p + int2(x, y), 0));
    return sum / float(boxSize * columns);
}
)";

// SMAA 1x (third_party/smaa) with its porting macros on this file's samplers. The passes draw the
// same triangle as the others: the neighbor offsets its vertex shaders would interpolate are
// linear in the position, so the pixel shaders compute them. The scene is gamma encoded, as SMAA
// expects for its edges (its non-sRGB path). The HIGH preset with the ULTRA preset's threshold:
// at 0.1 most edges of this game's dark scenes went unnoticed.
const char* kSmaaPrefix = R"(
cbuffer Smaa : register(b0) { float4 metrics; };  // 1 / size, size
SamplerState pointClamp : register(s0);
SamplerState linearClamp : register(s1);
#define SMAA_RT_METRICS metrics
#define SMAA_THRESHOLD 0.05
#define SMAA_MAX_SEARCH_STEPS 16
#define SMAA_MAX_SEARCH_STEPS_DIAG 8
#define SMAA_CORNER_ROUNDING 25
#define SMAA_CUSTOM_SL
#define SMAATexture2D(tex) Texture2D tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(linearClamp, coord, 0)
#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(pointClamp, coord, 0)
#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(linearClamp, coord, 0, offset)
#define SMAASample(tex, coord) tex.SampleLevel(linearClamp, coord, 0)
#define SMAASamplePoint(tex, coord) tex.SampleLevel(pointClamp, coord, 0)
#define SMAASampleOffset(tex, coord, offset) tex.SampleLevel(linearClamp, coord, 0, offset)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
#line 1
)";
const char* kSmaaPasses = R"(
Texture2D first : register(t0);
Texture2D second : register(t1);
Texture2D third : register(t2);
float2 smaaEdges(float4 position : SV_Position) : SV_Target {
    float2 uv = position.xy * metrics.xy;
    float4 offsets[3];
    SMAAEdgeDetectionVS(uv, offsets);
    return SMAAColorEdgeDetectionPS(uv, offsets, first);
}
float4 smaaWeights(float4 position : SV_Position) : SV_Target {
    float2 uv = position.xy * metrics.xy, pixel;
    float4 offsets[3];
    SMAABlendingWeightCalculationVS(uv, pixel, offsets);
    return SMAABlendingWeightCalculationPS(uv, pixel, offsets, first, second, third, 0.0);
}
float4 smaaBlend(float4 position : SV_Position) : SV_Target {
    float2 uv = position.xy * metrics.xy;
    float4 offset;
    SMAANeighborhoodBlendingVS(uv, offset);
    // Alpha stays exactly as resolved.
    return float4(SMAANeighborhoodBlendingPS(uv, offset, first, second).rgb, first.Load(int3(position.xy, 0)).a);
}
)";

float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float length3(const float a[3]) { return std::sqrt(dot3(a, a)); }

// M = World * View * Projection for row vectors (position * M). For a perspective
// P = [[px,0,0,0],[0,py,0,0],[0,0,a,1],[0,0,b,0]] the w column (rows 0-2) is WV's view axis,
// the z column is a times it, and M[3][2] = a * M[3][3] + b; x and y are perpendicular
// to w with lengths px and py times its length. World scale cancels out when uniform.
bool extractProjection(const float m[4][4], float zScale, float zOffset, Projection& out) {
    const float x[3] = {m[0][0], m[1][0], m[2][0]}, y[3] = {m[0][1], m[1][1], m[2][1]};
    const float z[3] = {m[0][2], m[1][2], m[2][2]}, w[3] = {m[0][3], m[1][3], m[2][3]};
    const float ww = dot3(w, w);
    if (!(ww > 1e-12f) || !std::isfinite(ww)) return false;
    const float scale = std::sqrt(ww), a = dot3(z, w) / ww;
    const float zw[3] = {z[1] * w[2] - z[2] * w[1], z[2] * w[0] - z[0] * w[2], z[0] * w[1] - z[1] * w[0]};
    if (length3(zw) > 1e-3f * length3(z) * scale) return false;  // not a perspective projection
    if (std::fabs(dot3(x, w)) > 1e-3f * length3(x) * scale || std::fabs(dot3(y, w)) > 1e-3f * length3(y) * scale)
        return false;  // off-center or skewed
    const float b = m[3][2] - a * m[3][3];
    const float px = length3(x) / scale, py = length3(y) / scale;
    // The main camera: 16:9, near/far below 1/10, a positive near plane.
    if (!(px > 0.0f) || std::fabs(py / px - host::pictureAspect()) > 0.02f || a < 0.9999f || a > 1.1f || !(b < 0.0f))
        return false;
    // a = f / (f - n) >= 1; just below 1 is rounding of an infinite far plane: anything
    // farther than that would decode to a negative depth.
    out = {px, py, (std::max)(a, 1.0f), b, zScale, zOffset};
    return true;
}

bool sameProjection(const Projection& p, const Projection& q) {
    auto close = [](float u, float v) { return std::fabs(u - v) <= 1e-3f * (std::max)(std::fabs(u), std::fabs(v)); };
    return close(p.px, q.px) && close(p.py, q.py) && std::fabs(p.a - q.a) <= 1e-5f && close(p.b, q.b) &&
           p.zScale == q.zScale && p.zOffset == q.zOffset;
}

}  // namespace

void PostEffects::initialize(ID3D11Device* device, ID3D11DeviceContext* context) {
    device_ = device;
    context_ = context;
    auto compile = [&](const char* entry, const char* profile) -> ID3DBlob* {
        ID3DBlob* code = nullptr;
        ID3DBlob* errors = nullptr;
        if (FAILED(D3DCompile(kPostShader, strlen(kPostShader), "postfx", nullptr, nullptr, entry, profile, 0, 0, &code,
                              &errors)))
            logf("[postfx] %s: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
        release(errors);
        return code;
    };
    if (ID3DBlob* code = compile("vs", "vs_5_0")) {
        device_->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex_);
        release(code);
    }
    const std::pair<const char*, ID3D11PixelShader**> pixelShaders[] = {
        {"prepass", &prepass_}, {"gtao", &gtao_}, {"blur", &blur_}, {"gtaoIndirect", &gtaoIndirect_},
        {"blurIndirect", &blurIndirect_}, {"apply", &apply_}, {"downsample", &downsample_}};
    for (const auto& [entry, shader] : pixelShaders)
        if (ID3DBlob* code = compile(entry, "ps_5_0")) {
            device_->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, shader);
            release(code);
        }
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(PostConstants);
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device_->CreateBuffer(&buffer, nullptr, &constants_);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    device_->CreateSamplerState(&sampler, &pointClamp_);
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    device_->CreateSamplerState(&sampler, &linearClamp_);
    ready_ = vertex_ && prepass_ && gtao_ && blur_ && gtaoIndirect_ && blurIndirect_ && apply_ && downsample_ &&
             constants_ && pointClamp_ && linearClamp_;
    if (!ready_) logf("[postfx] unavailable (shader or state creation failed)");
}

bool PostEffects::enabled() const {
    const host::Settings& s = host::settings();
    return ready_ && ((s.ambientOcclusion && s.aoStrength > 0) || s.sharpening > 0 || s.rimLight > 0 ||
                      (s.impactFocus > 0 && host::g_impactFocus.strength() > 0.0f));
}

bool PostEffects::wantsProjection() const {
    static const bool trace = traceEnabled("postfx");
    const host::Settings& s = host::settings();
    // While the menu is open the haze may be turned on for the paused frame (live preview).
    return ready_ && (s.ambientOcclusion || s.haze > 0 || s.rimLight > 0 || s.impactFocus > 0 || host::overlay::isOpen() || trace);
}

void PostEffects::noteProjection(const float* constants, float zScale, float zOffset) {
    // A few hundred depth-writing draws decide the vote; later ones only add cost.
    if (offered_ >= 256 || zScale == 0.0f) return;
    ++offered_;
    // The world-view-projection matrix is among the first constants: c0-c3 as rows in the
    // static mesh shaders (oPos = x*c0 + y*c1 + z*c2 + c3), c3-c6 as columns in the
    // terrain's (oPos.x = dp4(position, c3), ...). The checks in extractProjection keep
    // other data from passing.
    Projection projection;
    bool found = false;
    for (int base = 0; base < 8 && !found; ++base) {
        const float* c = constants + base * 4;
        float rows[4][4], columns[4][4];
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                rows[i][j] = c[i * 4 + j];
                columns[i][j] = c[j * 4 + i];
            }
        const bool byRows = extractProjection(rows, zScale, zOffset, projection);
        found = byRows || extractProjection(columns, zScale, zOffset, projection);
        if (found && (host::settings().hazeHeightFalloff > 0 || host::settings().rimLight > 0 || host::settings().impactFocus > 0 ||
                      host::overlay::isOpen()))
            noteOrientation(byRows ? rows : columns, projection);
    }
    if (!found) return;
    for (uint32_t i = 0; i < candidateCount_; ++i)
        if (sameProjection(candidates_[i].projection, projection)) {
            ++candidates_[i].votes;
            return;
        }
    if (candidateCount_ < std::size(candidates_)) candidates_[candidateCount_++] = {projection, 1};
}

void PostEffects::noteOrientation(const float m[4][4], const Projection& p) {
    // Row i of World * View * Projection is the object's axis i in clip space, row 3 its origin.
    const auto view = [&](int i, float out[3]) { out[0] = m[i][0] / p.px, out[1] = m[i][1] / p.py, out[2] = m[i][3]; };
    float right[3], up[3], ahead[3], origin[3];
    view(0, right), view(1, up), view(2, ahead), view(3, origin);
    const float length = length3(up);
    if (!(length > 1e-6f)) return;
    // Mirrored: the scene drawn upside down for the water's reflections.
    const float cross[3] = {right[1] * up[2] - right[2] * up[1], right[2] * up[0] - right[0] * up[2],
                            right[0] * up[1] - right[1] * up[0]};
    if (dot3(cross, ahead) < 0.0f) return;
    Orientation o;
    for (int i = 0; i < 3; ++i) {
        o.right[i] = right[i] / length, o.up[i] = up[i] / length, o.ahead[i] = ahead[i] / length;
        o.origin[i] = origin[i];
    }
    o.eye = -dot3(o.up, origin);
    for (uint32_t i = 0; i < tiltCount_; ++i) {
        const Orientation& q = tilts_[i].orientation;
        const auto apart = [](const float a[3], const float b[3]) {
            return std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]);
        };
        if (apart(q.up, o.up) < 3e-3f && apart(q.right, o.right) < 3e-3f && apart(q.origin, o.origin) < 3.0f) {
            ++tilts_[i].votes;
            return;
        }
    }
    if (tiltCount_ < std::size(tilts_)) tilts_[tiltCount_++] = {o, 1};
}

const Orientation* PostEffects::cameraOrientation() const {
    const Tilt* best = nullptr;
    for (uint32_t i = 0; i < tiltCount_; ++i)
        if (!best || tilts_[i].votes > best->votes) best = &tilts_[i];
    if (best) return &best->orientation;
    return lastTiltValid_ ? &lastTilt_ : nullptr;
}

const Projection* PostEffects::projection() const {
    const Candidate* best = nullptr;
    for (uint32_t i = 0; i < candidateCount_; ++i)
        if (!best || candidates_[i].votes > best->votes) best = &candidates_[i];
    if (best) return &best->projection;
    return lastFrameValid_ ? &lastFrame_ : nullptr;
}

void PostEffects::skipped(const char* reason) {
    skipReason_ = reason;
    ++skippedCount_;
}

bool PostEffects::ensure(Target& target, UINT width, UINT height, DXGI_FORMAT format) {
    if (target.texture && target.width == width && target.height == height && target.format == format) return true;
    release(target.view);
    release(target.target);
    release(target.texture);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &target.texture))) return false;
    device_->CreateRenderTargetView(target.texture, nullptr, &target.target);
    device_->CreateShaderResourceView(target.texture, nullptr, &target.view);
    if (!target.target || !target.view) {  // never cache a half-built target as valid
        release(target.view);
        release(target.target);
        release(target.texture);
        return false;
    }
    const float zero[4] = {0, 0, 0, 0};
    context_->ClearRenderTargetView(target.target, zero);  // new GPU memory is undefined (AMD)
    target.width = width;
    target.height = height;
    target.format = format;
    return true;
}

void PostEffects::writeConstants(const void* data, size_t size) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constants_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    std::memcpy(mapped.pData, data, size);
    context_->Unmap(constants_, 0);
}

// State shared by all passes; the backend sets all of its own again afterwards
// (forgetBoundState).
void PostEffects::bindCommonState() {
    ID3D11ShaderResourceView* unbound[16] = {};
    context_->PSSetShaderResources(0, 16, unbound);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_, nullptr, 0);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->RSSetState(nullptr);
    context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    ID3D11SamplerState* samplers[2] = {pointClamp_, linearClamp_};
    context_->PSSetSamplers(0, 2, samplers);
    context_->PSSetConstantBuffers(0, 1, &constants_);
}

void PostEffects::pass(ID3D11PixelShader* shader, const Target& target, ID3D11ShaderResourceView* const* inputs,
                       UINT count, const Target* second) {
    ID3D11RenderTargetView* targets[2] = {target.target, second ? second->target : nullptr};
    context_->OMSetRenderTargets(second ? 2 : 1, targets, nullptr);
    const D3D11_VIEWPORT viewport{0, 0, float(target.width), float(target.height), 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->PSSetShader(shader, nullptr, 0);
    context_->PSSetShaderResources(0, count, inputs);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* none[4] = {};
    context_->PSSetShaderResources(0, count, none);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
}

bool PostEffects::prepareSmaa() {
    if (smaaTried_) return smaaBlend_ != nullptr;
    smaaTried_ = true;
    const auto start = std::chrono::steady_clock::now();
    const std::string source =
        std::string(kSmaaPrefix) + reinterpret_cast<const char*>(kSmaaShader) + kSmaaPasses;
    auto shader = [&](const char* entry) {
        ID3DBlob *code = nullptr, *errors = nullptr;
        ID3D11PixelShader* result = nullptr;
        if (SUCCEEDED(D3DCompile(source.data(), source.size(), "smaa", nullptr, nullptr, entry, "ps_5_0", 0, 0, &code, &errors)))
            device_->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &result);
        else
            logf("[postfx] %s: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
        release(errors);
        release(code);
        return result;
    };
    auto lookup = [&](UINT width, UINT height, DXGI_FORMAT format, const void* bytes, UINT pitch) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{bytes, pitch, 0};
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        if (SUCCEEDED(device_->CreateTexture2D(&desc, &data, &texture)))
            device_->CreateShaderResourceView(texture, nullptr, &view);
        release(texture);  // the view holds it
        return view;
    };
    static_assert(sizeof(areaTexBytes) == AREATEX_SIZE && sizeof(searchTexBytes) == SEARCHTEX_SIZE);
    smaaArea_ = lookup(AREATEX_WIDTH, AREATEX_HEIGHT, DXGI_FORMAT_R8G8_UNORM, areaTexBytes, AREATEX_PITCH);
    smaaSearch_ = lookup(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, DXGI_FORMAT_R8_UNORM, searchTexBytes, SEARCHTEX_PITCH);
    smaaEdges_ = shader("smaaEdges");
    smaaWeights_ = shader("smaaWeights");
    if (smaaArea_ && smaaSearch_ && smaaEdges_ && smaaWeights_) smaaBlend_ = shader("smaaBlend");
    logf("[postfx] SMAA %s (%.0f ms)", smaaBlend_ ? "ready" : "unavailable",
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    return smaaBlend_ != nullptr;
}

ID3D11ShaderResourceView* PostEffects::smoothScene(ID3D11Texture2D* scene, ID3D11ShaderResourceView* sceneView) {
    if (!ready_ || !host::settings().smaa || !prepareSmaa()) return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    scene->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.SampleDesc.Count != 1 ||
        !ensure(smaaEdgesTarget_, desc.Width, desc.Height, DXGI_FORMAT_R8G8_UNORM) ||
        !ensure(smaaWeightsTarget_, desc.Width, desc.Height, DXGI_FORMAT_R8G8B8A8_UNORM) ||
        !ensure(smaaScene_, desc.Width, desc.Height, desc.Format))
        return nullptr;
    bindCommonState();
    const float metrics[4] = {1.0f / float(desc.Width), 1.0f / float(desc.Height), float(desc.Width), float(desc.Height)};
    writeConstants(metrics, sizeof(metrics));
    const float zero[4] = {0, 0, 0, 0};
    context_->ClearRenderTargetView(smaaEdgesTarget_.target, zero);  // pixels without an edge are discarded
    pass(smaaEdges_, smaaEdgesTarget_, &sceneView, 1);
    ID3D11ShaderResourceView* weights[3] = {smaaEdgesTarget_.view, smaaArea_, smaaSearch_};
    pass(smaaWeights_, smaaWeightsTarget_, weights, 3);
    ID3D11ShaderResourceView* blend[2] = {sceneView, smaaWeightsTarget_.view};
    pass(smaaBlend_, smaaScene_, blend, 2);
    ++smoothed_;
    return smaaScene_.view;
}

ID3D11ShaderResourceView* PostEffects::processScene(ID3D11Texture2D* scene, ID3D11ShaderResourceView* sceneView,
                                                    ID3D11Texture2D* depth, ID3D11ShaderResourceView* depthView,
                                                    uint64_t generation) {
    const host::Settings& settings = host::settings();
    const bool occlusion = settings.ambientOcclusion && settings.aoStrength > 0, sharpen = settings.sharpening > 0;
    // The rim light and the impact focus need to know where the player is in the picture.
    const Orientation* view = cameraOrientation();
    const bool placed = view && projection() && host::g_playerKnown;
    float focus = placed ? host::g_impactFocus.strength() * float(settings.impactFocus) / 100.0f : 0.0f;
    const bool rim = placed && settings.rimLight > 0;
    if (!ready_ || (!occlusion && !sharpen && !rim && !(focus > 0.0f))) return nullptr;
    if (lastValid_ && sceneView == lastScene_ && depthView == lastDepth_ && generation == lastGeneration_) {
        ++applied_;
        return output_.view;
    }
    D3D11_TEXTURE2D_DESC sceneDesc{}, depthDesc{};
    scene->GetDesc(&sceneDesc);
    if (sceneDesc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || sceneDesc.SampleDesc.Count != 1) {
        skipped("the scene is not RGBA8");
        return nullptr;
    }
    // Ambient occlusion needs this frame's camera (or the last frame's) and a depth resolve
    // of the scene's size. Without them the frame gets sharpening only, or stays as it is.
    const Projection* camera = occlusion || rim || focus > 0.0f ? projection() : nullptr;
    bool withDepth = camera != nullptr;
    if (withDepth) {
        depth->GetDesc(&depthDesc);
        // Resolved depth is R32G32 (x: the k_24_8 reading these passes use, y: k_24_8_FLOAT).
        withDepth = depthDesc.Format == DXGI_FORMAT_R32G32_FLOAT && depthDesc.Width == sceneDesc.Width &&
                        depthDesc.Height == sceneDesc.Height;
    }
    const bool withOcclusion = occlusion && withDepth, withRim = rim && withDepth;
    if (occlusion && !withOcclusion) {
        skipped(!camera ? "no camera projection this frame" : "the depth resolve differs from the scene");
        if (!sharpen) return nullptr;
    }
    const UINT width = sceneDesc.Width, height = sceneDesc.Height;
    const UINT halfWidth = (width + 1) / 2, halfHeight = (height + 1) / 2;
    const bool indirect = withOcclusion && settings.indirectLight;
    if (!ensure(output_, width, height, sceneDesc.Format) ||
        (withOcclusion && (!ensure(viewDepth_, halfWidth, halfHeight, DXGI_FORMAT_R32_FLOAT) ||
                           !ensure(occlusion_[0], halfWidth, halfHeight, DXGI_FORMAT_R16G16_FLOAT) ||
                           !ensure(occlusion_[1], halfWidth, halfHeight, DXGI_FORMAT_R16G16_FLOAT))) ||
        (indirect && (!ensure(indirect_[0], halfWidth, halfHeight, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
                      !ensure(indirect_[1], halfWidth, halfHeight, DXGI_FORMAT_R16G16B16A16_FLOAT)))) {
        skipped("cannot create the effect targets");
        lastValid_ = false;
        return nullptr;
    }

    bindCommonState();
    PostConstants k{};
    static const bool aoView = traceEnabled("aoview");
    k.debugView = aoView ? 1 : 0;
    k.maxDistance = kMaxDistance;
    k.sharpness = sharpen ? float(settings.sharpening - 1) / 99.0f : -1.0f;
    if (withDepth) {
        const Projection& p = *camera;
        k.ndcToViewMul[0] = 2.0f / p.px;
        k.ndcToViewMul[1] = -2.0f / p.py;
        k.ndcToViewAdd[0] = -1.0f / p.px;
        k.ndcToViewAdd[1] = 1.0f / p.py;
        k.projA = p.a;
        k.projB = p.b;
        k.depthScale = p.zScale;
        k.depthOffset = p.zOffset;
        if (placed) {
            const float x = host::g_playerPosition[0], y = host::g_playerPosition[1], z = host::g_playerPosition[2];
            for (int i = 0; i < 3; ++i) {
                k.player[i] = view->right[i] * x + view->up[i] * y + view->ahead[i] * z + view->origin[i];
                k.playerUp[i] = view->up[i];
                k.other[i] = view->right[i] * host::g_otherPosition[0] + view->up[i] * host::g_otherPosition[1] +
                             view->ahead[i] * host::g_otherPosition[2] + view->origin[i];
            }
            k.otherNear = host::g_otherNear ? 1.0f : 0.0f;
            k.rim = withRim ? float(settings.rimLight) / 100.0f : 0.0f;
            k.rimWidth = kRimWidth * 0.5f * float(height) * p.py;
            // Focused on the chest; none while the player is behind the camera or out of the picture.
            const float depthOf = k.player[2] + 110.0f * k.playerUp[2];
            const float cx = p.px * (k.player[0] + 110.0f * k.playerUp[0]) / (std::max)(depthOf, 1.0f);
            const float cy = p.py * (k.player[1] + 110.0f * k.playerUp[1]) / (std::max)(depthOf, 1.0f);
            if (depthOf > 1.0f && std::fabs(cx) < 1.0f && std::fabs(cy) < 1.0f) {
                k.focus = focus;
                k.focusCenter[0] = 0.5f + 0.5f * cx;
                k.focusCenter[1] = 0.5f - 0.5f * cy;
            }
        }
    }
    if (withOcclusion) {
        const Projection& p = *camera;
        k.radius = float(settings.aoRadius);
        k.projScale = 0.5f * float(halfHeight) * p.py;
        // XeGTAO's falloff: full weight up to 38.5% of the radius, none at the radius.
        const float falloffRange = 0.615f * k.radius;
        k.falloffMul = -1.0f / falloffRange;
        k.falloffAdd = (k.radius - falloffRange) / falloffRange + 1.0f;
        k.strength = float(settings.aoStrength) / 100.0f;
        k.texel[0] = 1.0f / float(halfWidth);
        k.texel[1] = 1.0f / float(halfHeight);
        writeConstants(&k, sizeof(k));
        pass(prepass_, viewDepth_, &depthView, 1);
        // The blurs carry the indirect light along (second target).
        ID3D11ShaderResourceView* gtaoInputs[2] = {viewDepth_.view, sceneView};
        pass(indirect ? gtaoIndirect_ : gtao_, occlusion_[0], gtaoInputs, indirect ? 2 : 1,
             indirect ? &indirect_[0] : nullptr);
        k.blurStep[0] = 1;
        writeConstants(&k, sizeof(k));
        ID3D11ShaderResourceView* horizontal[2] = {occlusion_[0].view, indirect_[0].view};
        pass(indirect ? blurIndirect_ : blur_, occlusion_[1], horizontal, indirect ? 2 : 1,
             indirect ? &indirect_[1] : nullptr);
        k.blurStep[0] = 0;
        k.blurStep[1] = 1;
        writeConstants(&k, sizeof(k));
        ID3D11ShaderResourceView* vertical[2] = {occlusion_[1].view, indirect_[1].view};
        pass(indirect ? blurIndirect_ : blur_, occlusion_[0], vertical, indirect ? 2 : 1,
             indirect ? &indirect_[0] : nullptr);
        k.indirectStrength = indirect ? kIndirectStrength : 0.0f;
    }
    k.texel[0] = 1.0f / float(width);
    k.texel[1] = 1.0f / float(height);
    writeConstants(&k, sizeof(k));
    ID3D11ShaderResourceView* inputs[4] = {sceneView, withDepth ? depthView : nullptr,
                                           withOcclusion ? occlusion_[0].view : nullptr,
                                           indirect ? indirect_[0].view : nullptr};
    pass(apply_, output_, inputs, 4);
    lastScene_ = sceneView;
    lastDepth_ = depthView;
    lastGeneration_ = generation;
    lastValid_ = true;
    ++applied_;
    return output_.view;
}

ID3D11ShaderResourceView* PostEffects::bloomSource(ID3D11ShaderResourceView* sceneView, UINT guestWidth,
                                                   UINT guestHeight, uint32_t scale, uint64_t generation) {
    if (!ready_ || scale < 2) return nullptr;
    if (bloomValid_ && sceneView == bloomScene_ && generation == bloomGeneration_) return bloom_.view;
    if (!ensure(bloom_, guestWidth, guestHeight, DXGI_FORMAT_R16G16B16A16_FLOAT)) {
        bloomValid_ = false;
        return nullptr;
    }
    bindCommonState();
    PostConstants k{};
    k.boxSize = int32_t(scale);
    k.boxWidth = float(scale) * host::wideFactor();
    writeConstants(&k, sizeof(k));
    pass(downsample_, bloom_, &sceneView, 1);
    bloomScene_ = sceneView;
    bloomGeneration_ = generation;
    bloomValid_ = true;
    return bloom_.view;
}

void PostEffects::endFrame() {
    logStatus();
    const Candidate* best = nullptr;
    for (uint32_t i = 0; i < candidateCount_; ++i)
        if (!best || candidates_[i].votes > best->votes) best = &candidates_[i];
    lastFrameValid_ = best != nullptr;
    if (best) lastFrame_ = best->projection;
    const Orientation* tilt = cameraOrientation();
    lastTiltValid_ = tilt != nullptr;
    if (tilt) lastTilt_ = *tilt;
    candidateCount_ = offered_ = tiltCount_ = 0;
    lastValid_ = bloomValid_ = false;
}

// TENCHU_TRACE=postfx, once a second: the camera the vote chose (expect aspect 1.778 and a
// steady field of view) and what happened to the composites since the last line.
void PostEffects::logStatus() {
    static const bool trace = traceEnabled("postfx");
    if (!trace) return;
    const uint64_t now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now().time_since_epoch()).count());
    if (now - statusAt_ < 1000) return;
    statusAt_ = now;
    uint32_t votes = 0, total = 0;
    const Candidate* best = nullptr;
    for (uint32_t i = 0; i < candidateCount_; ++i) {
        total += candidates_[i].votes;
        if (!best || candidates_[i].votes > best->votes) best = &candidates_[i];
    }
    if (best) {
        const Projection& p = best->projection;
        votes = best->votes;
        const float nearPlane = -p.b / p.a, farPlane = p.a > 1.0f ? p.b / (1.0f - p.a) : INFINITY;
        logf("[postfx] camera: fov %.1f deg, aspect %.3f, near %.2f, far %.0f, depth %+.0f*z%+.0f; "
             "%u of %u votes (%u candidates, %u draws offered)",
             2.0f * std::atan(1.0f / p.py) * 57.29578f, p.py / p.px, nearPlane, farPlane, p.zScale, p.zOffset, votes,
             total, candidateCount_, offered_);
    } else {
        logf("[postfx] camera: none this frame (%u depth-writing draws offered)", offered_);
    }
    if (const Orientation* o = cameraOrientation()) {
        uint32_t most = 0;
        for (uint32_t i = 0; i < tiltCount_; ++i) most = (std::max)(most, tilts_[i].votes);
        logf("[postfx] tilt: up %.3f %.3f %.3f, eye %.1f, ground %.1f; %u votes, %u candidates", o->up[0], o->up[1], o->up[2],
             o->eye, host::g_stageGround.load(), most, tiltCount_);
    }
    logf("[postfx] SMAA: %u scenes; composites: %u processed, %u left alone%s%s", smoothed_, applied_, skippedCount_,
         skipReason_ ? "; last reason: " : "", skipReason_ ? skipReason_ : "");
    smoothed_ = applied_ = skippedCount_ = 0;
    skipReason_ = nullptr;
}

}  // namespace tz::gpu
