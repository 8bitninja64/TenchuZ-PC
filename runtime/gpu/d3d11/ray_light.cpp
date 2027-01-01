#include "gpu/d3d11/ray_light.h"

#include "gpu/d3d11/post_effects.h"
#include "gpu/d3d11/shader_cache.h"
#include "gpu/light_scene.h"
#include "gpu/stage_models.h"
#include "host/settings.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>

namespace tz {
void logf(const char* format, ...);
}

namespace tz::gpu {
namespace {

constexpr int kLamps = 24, kBodies = 10;
struct Constants {
    float right[4], up[4], ahead[4];  // the world's axes as the camera sees them
    float origin[4];                  // and the world's origin
    float lens[4];                    // projection: x, y; depth: a, b
    float depth[4];                   // its scale and offset; 2 / the picture's size
    float eye[4];                     // in the world; the frame, for random numbers
    float before[5][4];               // right, up, ahead, origin, lens of the frame before
    float small_[4];                  // the size this is worked out at; picture pixels for one of it
    float moon[4];                    // the way to the main light; is there a frame before
    float how[4];                     // strength; red and blue swapped; lamps, bodies
    float lampAt[kLamps][4];          // place, reach
    float lampColor[kLamps][4];       // color, brightness
    float lampFrame[kLamps][4];       // where its own frame ends
    float ball[kBodies][4];
    float limb[kBodies * Body::kLimbs * 2][4];
};
struct PassConstants {
    float step[4];
};

const char* kRayLight = R"(
#define LAMPS 24
#define BODIES 10
#define LIMBS 14
cbuffer Light : register(b0) {
    float4 g_right, g_up, g_ahead, g_origin;
    float4 g_lens, g_depth, g_eye;
    float4 g_before[5];
    float4 g_small, g_moon, g_how;
    float4 g_lampAt[LAMPS], g_lampColor[LAMPS], g_lampFrame[LAMPS];
    float4 g_ball[BODIES], g_limb[BODIES * LIMBS * 2];
};
cbuffer Round : register(b1) { float4 g_step; };
ByteAddressBuffer g_nodes : register(t0);
ByteAddressBuffer g_triangles : register(t1);
Texture2D g_surface : register(t2);         // normal (two numbers), distance (0: sky), character (0: none)
Texture2D g_light : register(t3);           // light of the lamps and what bounces
Texture2D g_other : register(t4);           // what the lamps would give without characters; the sky's share; light squared; frames
Texture2D g_surfaceBefore : register(t5);
Texture2D g_lightBefore : register(t6);
Texture2D g_otherBefore : register(t7);
Texture2D g_scene : register(t8);
Texture2D<float2> g_depths : register(t9);

struct Two { float4 light : SV_Target0; float4 other : SV_Target1; };

float3 ToWorld(float3 v) { return float3(dot(g_right.xyz, v), dot(g_up.xyz, v), dot(g_ahead.xyz, v)); }
float Distance(int2 at) {
    float z = (g_depths.Load(int3(at, 0)).y - g_depth.y) / g_depth.x;
    return z >= 1.0 ? 0.0 : g_lens.w / (z - g_lens.z);
}
float3 RayOf(float2 pixel, float2 size) { return float3((pixel / size * 2.0 - 1.0) * float2(1.0, -1.0) / g_lens.xy, 1.0); }
float2 Fold(float3 n) {
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    return n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * (n.xy >= 0.0 ? 1.0 : -1.0);
}
float3 Unfold(float2 f) {
    float3 n = float3(f, 1.0 - abs(f.x) - abs(f.y));
    float t = saturate(-n.z);
    n.xy += n.xy >= 0.0 ? -t : t;
    return normalize(n);
}
float Bright(float3 c) { return dot(c, float3(0.30, 0.59, 0.11)); }

// ---- Rays ----
bool InBox(float3 low, float3 high, float3 from, float3 inverse, float reach, out float near_) {
    float3 a = (low - from) * inverse, b = (high - from) * inverse, first = min(a, b), last = max(a, b);
    near_ = max(max(first.x, first.y), max(first.z, 0.0));
    return near_ <= min(min(last.x, last.y), min(last.z, reach));
}
// How far the ray gets (reach: all the way), and the triangle in its way. any: the first one found will do.
float Trace(float3 from, float3 way, float reach, bool any_, out uint hit) {
    uint stack[32];
    int top = 0, node = 0;
    hit = ~0u;
    float3 inverse = 1.0 / (abs(way) < 1e-6 ? 1e-6 : way);
    [loop] for (uint guard = 0; guard < 2048; ++guard) {
        if (node >= 0) {
            uint4 a = g_nodes.Load4(node * 64), b = g_nodes.Load4(node * 64 + 16), c = g_nodes.Load4(node * 64 + 32), d = g_nodes.Load4(node * 64 + 48);
            float near0, near1;
            bool in0 = InBox(asfloat(a.xyz), asfloat(b.xyz), from, inverse, reach, near0);
            bool in1 = InBox(asfloat(c.xyz), asfloat(d.xyz), from, inverse, reach, near1);
            if (in0 && in1) {
                bool second = near1 < near0;
                if (top < 32) stack[top++] = second ? a.w : c.w;
                node = asint(second ? c.w : a.w);
                continue;
            }
            if (in0 || in1) {
                node = asint(in0 ? a.w : c.w);
                continue;
            }
        } else {
            uint leaf = uint(~node), first = leaf >> 3, last = first + (leaf & 7) + 1;
            [loop] for (uint i = first; i < last; ++i) {
                float3 corner = asfloat(g_triangles.Load3(i * 36)), u = asfloat(g_triangles.Load3(i * 36 + 12)), v = asfloat(g_triangles.Load3(i * 36 + 24));
                float3 h = cross(way, v), s = from - corner, q = cross(s, u);
                float whole = dot(u, h), f = abs(whole) > 1e-9 ? 1.0 / whole : 0.0;
                float p = f * dot(s, h), r = f * dot(way, q), t = f * dot(v, q);
                if (f != 0.0 && p >= 0.0 && r >= 0.0 && p + r <= 1.0 && t > 0.05 && t < reach) {
                    reach = t, hit = i;
                    if (any_) return t;
                }
            }
        }
        if (top == 0) break;
        node = asint(stack[--top]);
    }
    return reach;
}
// The same for the characters but one (skip, from 1 on): true when one is in the way, and how far.
bool TraceBodies(float3 from, float3 way, float reach, uint skip, out float at) {
    at = reach;
    bool found = false;
    [loop] for (uint b = 0; b < uint(g_how.w); ++b) {
        float3 to = g_ball[b].xyz - from;
        float along = dot(to, way), away = dot(to, to) - along * along, radius = g_ball[b].w;
        if (b + 1 == skip || away > radius * radius || along < -radius || along > reach + radius) continue;
        [loop] for (uint l = 0; l < LIMBS; ++l) {
            float4 p = g_limb[(b * LIMBS + l) * 2], q = g_limb[(b * LIMBS + l) * 2 + 1];
            // The nearest places of two lines.
            float3 side = q.xyz - p.xyz, between = from - p.xyz;
            float e = dot(side, side), c = dot(way, between), f = dot(side, between), d = dot(way, side);
            float s = e - d * d > 1e-3 ? clamp((d * f - c * e) / (e - d * d), 0.0, reach) : 0.0;
            float t = saturate((d * s + f) / max(e, 1e-3));
            s = clamp(dot(p.xyz + side * t - from, way), 0.0, reach);
            float3 gap = from + way * s - p.xyz - side * t;
            float thick = lerp(p.w, q.w, t);
            if (dot(gap, gap) < thick * thick && s < at) at = s, found = true;
        }
    }
    return found;
}

// ---- Random numbers ----
static uint3 g_random;
float3 Random() {  // pcg3d (Jarzynski and Olano)
    g_random = g_random * 1664525u + 1013904223u;
    g_random.x += g_random.y * g_random.z, g_random.y += g_random.z * g_random.x, g_random.z += g_random.x * g_random.y;
    g_random ^= g_random >> 16u;
    g_random.x += g_random.y * g_random.z, g_random.y += g_random.z * g_random.x, g_random.z += g_random.x * g_random.y;
    return float3(g_random >> 8u) / 16777216.0;
}
float3 OnBall(float2 r) {
    float z = r.x * 2.0 - 1.0, s = sqrt(saturate(1.0 - z * z));
    return float3(s * cos(6.2831853 * r.y), s * sin(6.2831853 * r.y), z);
}

// What lamp i gives a place with nothing in between, against the title's common light (1).
float Lamp(uint i, float3 P, float3 N) {
    float3 to = g_lampAt[i].xyz - P;
    float d2 = dot(to, to), x = d2 / (g_lampAt[i].w * g_lampAt[i].w);
    if (x >= 1.0) return 0.0;
    float slant = saturate(dot(N, to) / sqrt(d2 + 1e-3) * 0.9 + 0.1);
    return g_lampColor[i].w * slant * (1.0 - x * x) * (1.0 - x) / (1.0 + d2 / 52000.0);
}
// One of the lamps, the brighter here the likelier; the sum of all.
float Choose(float3 P, float3 N, float random, out uint lamp) {
    float sum = 0.0;
    lamp = 0;
    [loop] for (uint i = 0; i < uint(g_how.z); ++i) {
        float e = Lamp(i, P, N);
        if (e <= 0.0) continue;
        sum += e;
        float share = e / sum;
        if (random < share) lamp = i, random /= share;
        else random = (random - share) / max(1.0 - share, 1e-6);
    }
    return sum;
}
// The way to a place on that lamp. It ends before the lantern's own paper and frame.
float ToLamp(uint lamp, float3 P, float2 random, out float3 way) {
    float3 to = g_lampAt[lamp].xyz + OnBall(random) * 9.0 - P;
    float d = length(to);
    way = to / max(d, 1e-3);
    return d - g_lampFrame[lamp].x;
}

float4 vsFull(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0); }

// ---- What is where ----
float4 psSurface(float4 position : SV_Position) : SV_Target {
    int2 at = int2(position.xy * g_small.zw), apart = max(1, int2(g_small.zw * 0.5 + 0.5));
    float z = Distance(at);
    if (z <= 0.0) return 0.0;
    float2 size = 2.0 / g_depth.zw;
    float3 own = RayOf(at + 0.5, size) * z;
    float l = Distance(at - int2(apart.x, 0)), r = Distance(at + int2(apart.x, 0)), t = Distance(at - int2(0, apart.y)), b = Distance(at + int2(0, apart.y));
    float3 X = abs(r - z) < abs(z - l) ? RayOf(at + 0.5 + float2(apart.x, 0), size) * r - own : own - RayOf(at + 0.5 - float2(apart.x, 0), size) * l;
    float3 Y = abs(b - z) < abs(z - t) ? RayOf(at + 0.5 + float2(0, apart.y), size) * b - own : own - RayOf(at + 0.5 - float2(0, apart.y), size) * t;
    float3 N = cross(X, Y);
    N = dot(N, N) > 1e-12 ? normalize(N) : normalize(-own);
    if (dot(N, own) > 0.0) N = -N;
    // A character's own limbs shade nothing on it: they are only roughly where its skin is.
    float3 P = g_eye.xyz + ToWorld(own);
    uint who = 0;
    [loop] for (uint body = 0; body < uint(g_how.w); ++body) {
        float3 to = P - g_ball[body].xyz;
        if (dot(to, to) > (g_ball[body].w + 25.0) * (g_ball[body].w + 25.0)) continue;
        [loop] for (uint i = 0; i < LIMBS; ++i) {
            float4 p = g_limb[(body * LIMBS + i) * 2], q = g_limb[(body * LIMBS + i) * 2 + 1];
            float3 side = q.xyz - p.xyz;
            float s = saturate(dot(P - p.xyz, side) / max(dot(side, side), 1e-3)), thick = lerp(p.w, q.w, s);
            // Near the feet only what is above the ground.
            float more = P.y < g_ball[body].y - g_ball[body].w + 12.0 ? 1.5 : 11.0;
            if (distance(P, p.xyz + side * s) < thick + more) who = body + 1;
        }
    }
    return float4(Fold(ToWorld(N)), z, who);
}

// ---- The rays of each pixel ----
Two TraceLight(float4 position, uint samples, bool bounce) {
    Two o;
    float4 surface = g_surface.Load(int3(position.xy, 0));
    o.light = 0.0, o.other = float4(0.0, 1.0, 0.0, 0.0);
    if (surface.z <= 0.0) return o;
    g_random = uint3(uint2(position.xy), uint(g_eye.w));
    uint who = uint(surface.w + 0.5), hit;
    float3 N = Unfold(surface.xy), to = ToWorld(RayOf((floor(position.xy) * g_small.zw + floor(g_small.zw * 0.5) + 0.5), 2.0 / g_depth.zw) * surface.z);
    float3 P = g_eye.xyz + to + N * (1.0 + surface.z * 0.0015) - normalize(to) * (0.5 + surface.z * 0.001);
    float away, sum = 0.0;
    float3 way;
    [loop] for (uint s = 0; s < samples; ++s) {
        float3 random = Random();
        uint lamp;
        sum = Choose(P, N, random.z, lamp);
        if (sum <= 0.0) break;
        float reach = ToLamp(lamp, P, random.xy, way);
        float light = sum / float(samples);
        if (reach > 0.0 && Trace(P, way, reach, true, hit) < reach) continue;
        o.other.x += light;
        if (reach > 0.0 && TraceBodies(P, way, reach, who, away)) continue;
        o.light.rgb += light * g_lampColor[lamp].rgb;
    }
    float sky = 1.0;
    if (who) {
        // The title lets the moon shine on characters under a roof as well.
        float3 random = Random();
        way = normalize(g_moon.xyz + OnBall(random.xy) * 0.04);
        if (Trace(P, way, 6000.0, true, hit) < 6000.0) sky = 0.62;
    }
    if (bounce) {
        float3 random = Random();
        way = normalize(N + OnBall(random.xy) * 0.999);
        const float kFar = 650.0;
        float d = Trace(P, way, kFar, false, hit), body;
        if (TraceBodies(P, way, d, who, body)) d = body, hit = ~0u;
        sky *= lerp(0.55, 1.0, smoothstep(0.0, 260.0, d));
        if (hit != ~0u) {
            float3 n = normalize(cross(asfloat(g_triangles.Load3(hit * 36 + 12)), asfloat(g_triangles.Load3(hit * 36 + 24))));
            if (dot(n, way) > 0.0) n = -n;
            float3 there = P + way * d + n * 1.5;
            uint lamp;
            float light = Choose(there, n, random.z, lamp);
            if (light > 0.0) {
                float reach = ToLamp(lamp, there, Random().xy, way);
                if (reach <= 0.0 || Trace(there, way, reach, true, hit) >= reach) o.light.rgb += 0.42 * light * g_lampColor[lamp].rgb;
            }
        }
    }
    o.other.y = sky;
    float bright = Bright(o.light.rgb);
    o.other.z = bright * bright;
    return o;
}
Two psTrace(float4 position : SV_Position) { return TraceLight(position, 2, true); }
Two psTraceLow(float4 position : SV_Position) { return TraceLight(position, 1, false); }

// ---- Gathered over the last frames ----
Two psKeep(float4 position : SV_Position) {
    Two o;
    int3 at = int3(position.xy, 0);
    float4 surface = g_surface.Load(at);
    o.light = g_light.Load(at), o.other = g_other.Load(at);
    o.other.w = 1.0;
    if (surface.z <= 0.0 || g_moon.w < 0.5) return o;
    float3 P = g_eye.xyz + ToWorld(RayOf((floor(position.xy) * g_small.zw + floor(g_small.zw * 0.5) + 0.5), 2.0 / g_depth.zw) * surface.z);
    float3 v = g_before[0].xyz * P.x + g_before[1].xyz * P.y + g_before[2].xyz * P.z + g_before[3].xyz;
    if (v.z < 5.0) return o;
    // Back through the picture pixel each of these stands for (see psSurface), or the light creeps away.
    float2 place = ((v.xy * g_before[4].xy / v.z * float2(0.5, -0.5) + 0.5) * 2.0 / g_depth.zw - floor(g_small.zw * 0.5) - 0.5) / g_small.zw;
    int2 corner = int2(floor(place));
    float2 part = place - corner;
    float4 light = 0.0, other = 0.0;
    float total = 0.0;
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 offset = int2(i & 1, i >> 1), q = corner + offset;
        if (any(q < 0) || any(q >= int2(g_small.xy))) continue;
        float4 s = g_surfaceBefore.Load(int3(q, 0));
        float w = (offset.x ? part.x : 1.0 - part.x) * (offset.y ? part.y : 1.0 - part.y);
        if (s.z <= 0.0 || abs(s.z - v.z) > 2.0 + v.z * 0.02 || abs(s.w - surface.w) > 0.5 || dot(Unfold(s.xy), Unfold(surface.xy)) < 0.6) w = 0.0;
        light += w * g_lightBefore.Load(int3(q, 0)), other += w * g_otherBefore.Load(int3(q, 0)), total += w;
    }
    if (total < 0.05) return o;
    light /= total, other /= total;
    // What can not be any more (a shadow that moved on) is brought to what is around now.
    float4 mean = 0.0, square = 0.0;
    float2 mean2 = 0.0, square2 = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
        [unroll] for (int x = -2; x <= 2; ++x) {
            float4 c = g_light.Load(at + int3(x, y, 0));
            float2 d = g_other.Load(at + int3(x, y, 0)).xy;
            mean += c, square += c * c, mean2 += d, square2 += d * d;
        }
    mean /= 25.0, mean2 /= 25.0;
    float4 spread = sqrt(max(square / 25.0 - mean * mean, 0.0)) * 1.1 + 0.03;
    float2 spread2 = sqrt(max(square2 / 25.0 - mean2 * mean2, 0.0)) * 1.1 + 0.03;
    float4 held = clamp(light, mean - spread, mean + spread);
    other.xy = clamp(other.xy, mean2 - spread2, mean2 + spread2);
    float count = min(other.w, surface.w > 0.5 ? 9.0 : 28.0) * (1.0 - 0.5 * saturate(Bright(abs(held.rgb - light.rgb)) * 2.0)) + 1.0;
    o.light = lerp(held, o.light, 1.0 / count);
    o.other.xyz = lerp(other.xyz, o.other.xyz, 1.0 / count);
    o.other.w = count;
    return o;
}

// ---- Smoothed along each surface, where it still is noisy ----
Two psSmooth(float4 position : SV_Position) {
    Two o;
    int3 at = int3(position.xy, 0);
    float4 surface = g_surface.Load(at), light = g_light.Load(at), other = g_other.Load(at);
    o.light = light, o.other = other;
    if (surface.z <= 0.0) return o;
    float3 N = Unfold(surface.xy), own = ToWorld(RayOf(floor(position.xy) * g_small.zw + floor(g_small.zw * 0.5) + 0.5, 2.0 / g_depth.zw) * surface.z);
    float noise = 0.0, n = 0.0;
    [unroll] for (int v = -1; v <= 1; ++v)
        [unroll] for (int u = -1; u <= 1; ++u) {
            float3 c = g_light.Load(at + int3(u, v, 0)).rgb;
            float b = Bright(c);
            noise += max(g_other.Load(at + int3(u, v, 0)).z - b * b, 0.0), n += 1.0;
        }
    float bright = Bright(light.rgb), allowed = 0.02 + 0.03 * bright + (2.2 * sqrt(noise / n) + (other.w < 4.0 ? 0.5 : 0.0)) / (1.0 + g_step.x * 0.25);
    float total = 1.0, apart = 0.6 + surface.z * 0.004;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            if (x == 0 && y == 0) continue;
            int2 q = at.xy + int2(x, y) * int(g_step.x);
            if (any(q < 0) || any(q >= int2(g_small.xy))) continue;
            float4 s = g_surface.Load(int3(q, 0));
            if (s.z <= 0.0 || abs(s.w - surface.w) > 0.5) continue;
            float3 there = ToWorld(RayOf(q * g_small.zw + floor(g_small.zw * 0.5) + 0.5, 2.0 / g_depth.zw) * s.z);
            float4 l = g_light.Load(int3(q, 0));
            float w = (x == 0 || y == 0 ? 0.5 : 0.25) * 1.2;
            w *= exp(-abs(dot(there - own, N)) / apart) * pow(saturate(dot(Unfold(s.xy), N)), 16.0) * exp(-abs(Bright(l.rgb) - bright) / allowed);
            light += w * l, other.xyz += w * g_other.Load(int3(q, 0)).xyz, total += w;
        }
    o.light = light / total, o.other.xyz = other.xyz / total;
    return o;
}

// ---- Into the picture ----
float3 Linear(float3 c) { c = pow(saturate(c), 2.2); return g_how.y > 0.5 ? c.bgr : c; }
float3 Shown(float3 c) { c = pow(saturate(c), 1.0 / 2.2); return g_how.y > 0.5 ? c.bgr : c; }
float4 psLight(float4 position : SV_Position) : SV_Target {
    int2 pixel = int2(position.xy);
    float4 scene = g_scene.Load(int3(pixel, 0));
    float z = Distance(pixel);
    if (z <= 0.0) return scene;
    float2 place = (position.xy - floor(g_small.zw * 0.5) - 0.5) / g_small.zw, part = frac(place);
    int2 corner = int2(floor(place));
    float4 light = 0.0, other = 0.0;
    float total = 0.0, who = 0.0;
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 offset = int2(i & 1, i >> 1), q = clamp(corner + offset, 0, int2(g_small.xy) - 1);
        float4 s = g_surface.Load(int3(q, 0));
        if (s.z <= 0.0) continue;
        float w = ((offset.x ? part.x : 1.0 - part.x) * (offset.y ? part.y : 1.0 - part.y) + 0.01) / (0.002 + abs(s.z - z) / z);
        light += w * g_light.Load(int3(q, 0)), other += w * g_other.Load(int3(q, 0)), who += w * (s.w > 0.5 ? 1.0 : 0.0), total += w;
    }
    if (total <= 0.0) return scene;
    light /= total, other /= total, who /= total;
#ifdef SHOW
    return float4(light.rgb * 0.25, 1.0);
#endif
    // The picture holds the title's own light: its common light (1 here) and its painted pools under the lamps.
    // Those go where the lamps really reach; characters have only half of a pool from the title.
    // A pool has the lamp's color already: twice would be pink.
    light.rgb = lerp(light.rgb, Bright(light.rgb), 0.75 * other.x / (0.6 + other.x) * (1.0 - 0.5 * who));
    float3 ratio = (other.y + light.rgb * lerp(1.8, 1.15, who)) / (1.0 + other.x * lerp(1.0, 0.45, who));
    ratio = lerp(1.0, ratio, g_how.x * exp(-z / 9000.0));
    float3 before = Linear(scene.rgb);
    // Deep red here is the title's own glow of a fire on the ground, not the ground's color: more light on it is
    // the lamp's, not more red.
    float highest = max(before.r, max(before.g, before.b)), strong = (highest - min(before.r, min(before.g, before.b))) / max(highest, 1e-4);
    float3 ground = lerp(before, Bright(before), 0.85 * smoothstep(0.35, 0.8, strong) * saturate(before.r * 12.0 - 0.3));
    float3 after = max(before * min(ratio, 1.0) + ground * max(ratio - 1.0, 0.0), 0.0);
    // Nothing burns out that did not before.
    float3 most = max(before, 0.60);
    after = after <= most ? after : most + (1.0 - most) * (1.0 - exp(-(after - most) / (1.0 - most + 1e-3)));
    float grain = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715)))) - 0.5;
    return float4(Shown(after) + grain / 255.0, scene.a);
}
)";

template <typename T> void release(T*& object) {
    if (object) object->Release();
    object = nullptr;
}

}  // namespace

std::string RayLight::source(const char* entry) { return std::string("#define ") + entry + " main\n" + kRayLight; }

struct RayLight::Shaders {
    ID3D11VertexShader* full = nullptr;
    ID3D11PixelShader *surface = nullptr, *trace = nullptr, *traceLow = nullptr, *keep = nullptr, *smooth = nullptr, *light = nullptr;
    std::atomic<bool> made{false};
};

bool RayLight::ready(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (!shaders_) {
        device_ = device, context_ = context;
        shaders_ = new Shaders;  // kept until the program ends: the thread below writes into it
        D3D11_BUFFER_DESC buffer{sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        device->CreateBuffer(&buffer, nullptr, &constants_);
        buffer.ByteWidth = sizeof(PassConstants);
        device->CreateBuffer(&buffer, nullptr, &pass_);
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        device->CreateRasterizerState(&raster, &raster_);
        std::thread([device, shaders = shaders_] {
            bool all = true;
            const auto compiled = [&](const char* entry, const char* profile, auto create) {
                ID3DBlob* errors = nullptr;
                if (ID3DBlob* code = shader_cache::compile(source(entry), profile, &errors)) {
                    create(code->GetBufferPointer(), code->GetBufferSize());
                    code->Release();
                } else {
                    all = false;
                    logf("[light] %s did not compile: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                }
                if (errors) errors->Release();
            };
            const auto pixel = [&](const char* entry, ID3D11PixelShader*& shader) {
                compiled(entry, "ps_5_0", [&](const void* code, size_t size) { device->CreatePixelShader(code, size, nullptr, &shader); });
            };
            compiled("vsFull", "vs_5_0", [&](const void* code, size_t size) { device->CreateVertexShader(code, size, nullptr, &shaders->full); });
            pixel("psSurface", shaders->surface), pixel("psTrace", shaders->trace), pixel("psTraceLow", shaders->traceLow);
            pixel("psKeep", shaders->keep), pixel("psSmooth", shaders->smooth), pixel("psLight", shaders->light);
            shaders->made = all && shaders->full && shaders->surface && shaders->trace && shaders->traceLow && shaders->keep && shaders->smooth && shaders->light;
        }).detach();
    }
    return shaders_->made && constants_ && pass_ && raster_;
}

bool RayLight::make(Target& t, UINT width, UINT height, DXGI_FORMAT format) {
    release(t.view), release(t.target), release(t.texture);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width, desc.Height = height, desc.ArraySize = desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    return SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &t.texture)) && SUCCEEDED(device_->CreateRenderTargetView(t.texture, nullptr, &t.target)) &&
           SUCCEEDED(device_->CreateShaderResourceView(t.texture, nullptr, &t.view));
}

bool RayLight::ensureTargets(UINT width, UINT height, UINT smallWidth, UINT smallHeight) {
    if (width_ == width && height_ == height && smallWidth_ == smallWidth && smallHeight_ == smallHeight) return picture_.view != nullptr;
    width_ = width, height_ = height, smallWidth_ = smallWidth, smallHeight_ = smallHeight;
    lastFrame_ = 0;
    bool all = make(picture_, width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
    for (int i = 0; i < 2 && all; ++i) {
        all = make(surface_[i], smallWidth, smallHeight, DXGI_FORMAT_R32G32B32A32_FLOAT) && make(traced_[i], smallWidth, smallHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
        for (int j = 0; j < 2 && all; ++j)
            all = make(kept_[i][j], smallWidth, smallHeight, DXGI_FORMAT_R16G16B16A16_FLOAT) && make(smooth_[i][j], smallWidth, smallHeight, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    if (!all) release(picture_.view);
    return all;
}

bool RayLight::ensureStage() {
    const auto shape = stageShape();
    if (!shape || shape->tree.nodes.empty()) return false;
    if (shape->number == stage_) return nodesView_ && trianglesView_;
    stage_ = shape->number, lastFrame_ = 0;
    release(nodesView_), release(nodes_), release(trianglesView_), release(triangles_);
    const auto raw = [&](const void* data, size_t size, ID3D11Buffer*& buffer, ID3D11ShaderResourceView*& view) {
        D3D11_BUFFER_DESC desc{UINT(size), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS, 0};
        const D3D11_SUBRESOURCE_DATA from{data, 0, 0};
        if (FAILED(device_->CreateBuffer(&desc, &from, &buffer))) return;
        D3D11_SHADER_RESOURCE_VIEW_DESC about{};
        about.Format = DXGI_FORMAT_R32_TYPELESS;
        about.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        about.BufferEx.NumElements = UINT(size / 4);
        about.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        device_->CreateShaderResourceView(buffer, &about, &view);
    };
    raw(shape->tree.nodes.data(), shape->tree.nodes.size() * sizeof(RayTree::Node), nodes_, nodesView_);
    raw(shape->tree.triangles.data(), shape->tree.triangles.size() * sizeof(RayTree::Triangle), triangles_, trianglesView_);
    return nodesView_ && trianglesView_;
}

ID3D11ShaderResourceView* RayLight::draw(ID3D11ShaderResourceView* scene, ID3D11Texture2D* depth, ID3D11ShaderResourceView* depthView,
                                         const Projection& camera, const Orientation& view, uint64_t frame, bool swapped) {
    const host::Settings& s = host::settings();
    if (!s.realTimeLight || !ensureStage()) return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    depth->GetDesc(&desc);
    // 720 lines (360 for "low") at most, whatever the picture has.
    const UINT part = (std::max)(1u, UINT(std::lround(float(desc.Height) / (s.realTimeLight == 2 ? 720.0f : 360.0f))));
    if (!ensureTargets(desc.Width, desc.Height, desc.Width / part, desc.Height / part)) return nullptr;
    const LightScene now = LightScenes::get(frame);

    static Constants c;
    std::memset(&c, 0, sizeof(c));
    const auto axis = [](float (&to)[4], const float (&from)[3]) { std::memcpy(to, from, sizeof(from)); };
    axis(c.right, view.right), axis(c.up, view.up), axis(c.ahead, view.ahead), axis(c.origin, view.origin);
    c.lens[0] = camera.px, c.lens[1] = camera.py, c.lens[2] = camera.a, c.lens[3] = camera.b;
    c.depth[0] = camera.zScale, c.depth[1] = camera.zOffset, c.depth[2] = 2.0f / float(desc.Width), c.depth[3] = 2.0f / float(desc.Height);
    const auto dot = [&](const float (&a)[3]) { return a[0] * view.origin[0] + a[1] * view.origin[1] + a[2] * view.origin[2]; };
    c.eye[0] = -dot(view.right), c.eye[1] = -dot(view.up), c.eye[2] = -dot(view.ahead), c.eye[3] = float(frame & 0xFFFF);
    std::memcpy(c.before, before_, sizeof(before_));
    std::memcpy(before_, &c, sizeof(before_));  // right, up, ahead, origin, lens
    c.small_[0] = float(smallWidth_), c.small_[1] = float(smallHeight_), c.small_[2] = c.small_[3] = float(part);
    std::memcpy(c.moon, now.mainLight, sizeof(now.mainLight));
    c.moon[3] = lastFrame_ && frame > lastFrame_ && frame - lastFrame_ < 4 ? 1.0f : 0.0f;
    lastFrame_ = frame;
    const size_t lamps = (std::min)(now.lamps.size(), size_t(kLamps)), bodies = (std::min)(now.bodies.size(), size_t(kBodies));
    c.how[0] = float(s.realTimeLightStrength) / 100.0f, c.how[1] = swapped ? 1.0f : 0.0f, c.how[2] = float(lamps), c.how[3] = float(bodies);
    for (size_t i = 0; i < lamps; ++i) {
        const Lamp& lamp = now.lamps[i];
        std::memcpy(c.lampAt[i], lamp.at, 12), c.lampAt[i][3] = lamp.reach;
        const float bright = (std::max)(0.30f * lamp.color[0] + 0.59f * lamp.color[1] + 0.11f * lamp.color[2], 1e-3f);
        for (int k = 0; k < 3; ++k) c.lampColor[i][k] = lamp.color[k] / bright;
        c.lampColor[i][3] = bright, c.lampFrame[i][0] = lamp.frame;
    }
    for (size_t b = 0; b < bodies; ++b) {
        std::memcpy(c.ball[b], now.bodies[b].middle, 16);
        std::memcpy(c.limb[b * Body::kLimbs * 2], now.bodies[b].limbs.data(), sizeof(Limb) * Body::kLimbs);
    }
    context_->UpdateSubresource(constants_, 0, nullptr, &c, 0, 0);

    now_ ^= 1;
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(shaders_->full, nullptr, 0);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->RSSetState(raster_);
    context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    ID3D11Buffer* buffers[2] = {constants_, pass_};
    context_->PSSetConstantBuffers(0, 2, buffers);
    ID3D11ShaderResourceView* none[10] = {};
    const auto pass = [&](ID3D11PixelShader* shader, UINT width, UINT height, std::initializer_list<const Target*> targets,
                          const Target* light, const Target* other, bool surfaces = true) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->PSSetShaderResources(0, 10, none);
        ID3D11RenderTargetView* to[2] = {};
        UINT count = 0;
        for (const Target* t : targets) to[count++] = t->target;
        context_->OMSetRenderTargets(count, to, nullptr);
        const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
        context_->RSSetViewports(1, &viewport);
        ID3D11ShaderResourceView* views[10] = {nodesView_, trianglesView_, surfaces ? surface_[now_].view : nullptr, light ? light->view : nullptr,
                                               other ? other->view : nullptr, surface_[now_ ^ 1].view, kept_[now_ ^ 1][0].view, kept_[now_ ^ 1][1].view, scene, depthView};
        for (const Target* t : targets)
            for (auto& v : views)
                if (v == t->view) v = nullptr;
        context_->PSSetShaderResources(0, 10, views);
        context_->PSSetShader(shader, nullptr, 0);
        context_->Draw(3, 0);
    };
    pass(shaders_->surface, smallWidth_, smallHeight_, {&surface_[now_]}, nullptr, nullptr, false);
    pass(s.realTimeLight == 2 ? shaders_->trace : shaders_->traceLow, smallWidth_, smallHeight_, {&traced_[0], &traced_[1]}, nullptr, nullptr);
    pass(shaders_->keep, smallWidth_, smallHeight_, {&kept_[now_][0], &kept_[now_][1]}, &traced_[0], &traced_[1]);
    const Target* from = kept_[now_];
    for (int i = 0, rounds = s.realTimeLight == 2 ? 4 : 3; i < rounds; ++i) {
        const PassConstants p{{float(1 << i), 0, 0, 0}};
        context_->UpdateSubresource(pass_, 0, nullptr, &p, 0, 0);
        const Target* to = smooth_[i & 1];
        pass(shaders_->smooth, smallWidth_, smallHeight_, {&to[0], &to[1]}, &from[0], &from[1]);
        from = to;
    }
    pass(shaders_->light, width_, height_, {&picture_}, &from[0], &from[1]);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->PSSetShaderResources(0, 10, none);
    return picture_.view;
}

}  // namespace tz::gpu
