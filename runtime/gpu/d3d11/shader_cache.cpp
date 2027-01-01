#include "gpu/d3d11/shader_cache.h"

#include "gpu/d3d11/night_sky.h"
#include "gpu/d3d11/ray_light.h"
#include "gpu/d3d11/round_outline.h"
#include "gpu/d3d11/weather_effects.h"
#include "gpu/effect_shaders.h"
#include "gpu/xenos/translator.h"
#include "host/settings.h"
#include "kernel/kernel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <thread>

#ifndef _WIN32
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tz::gpu::shader_cache {
namespace {

// The disc's effect files, each a set of the title's shaders.
constexpr const char* kEffects[] = {"K2XSkinMesh", "K2XMesh", "water", "Cloth", "Tree", "Grass", "Shoji",
                                    "hdr", "K2XSprite", "K2XCommon", "Particle", "Naruko"};

const char* profileOf(xenos::ShaderType type) { return type == xenos::ShaderType::Pixel ? "ps_5_0" : "vs_5_0"; }

// Written beside its final name first: a stopped compile never leaves half a shader behind.
void store(const std::filesystem::path& path, ID3DBlob* code) {
    static std::atomic<uint32_t> serial{0};
#ifdef _WIN32
    const unsigned long process = GetCurrentProcessId();
#else
    const unsigned long process = (unsigned long)getpid();
#endif
    wchar_t suffix[40];
    swprintf(suffix, 40, L".%lx-%x.tmp", process, serial++);
    const std::filesystem::path part = path.wstring() + suffix;
    std::FILE* file = _wfopen(part.c_str(), L"wb");
    if (!file) return;
    const bool written = std::fwrite(code->GetBufferPointer(), 1, code->GetBufferSize(), file) == code->GetBufferSize();
    const bool closed = std::fclose(file) == 0;
    std::error_code error;
    if (written && closed) std::filesystem::rename(part, path, error);
    if (!written || !closed || error) std::filesystem::remove(part, error);
}

}  // namespace

namespace {
// Inserts text after the only occurrence of anchor.
bool insertAfter(std::string& source, const std::string& anchor, const std::string& text) {
    const size_t at = source.find(anchor);
    if (at == std::string::npos || source.find(anchor, at + 1) != std::string::npos) return false;
    source.insert(at + anchor.size(), text);
    return true;
}
}  // namespace

std::string adjustableComposite(const std::string& hlsl) {
    std::string source = hlsl;
    // r0 holds the earlier frame (wzyx), r2 the scene (xywz), r4 the star glare and r1 the bloom, which
    // are only added. With c3 set the shader mixes half of the earlier frame in, else it adds c0 of it.
    const bool effects = insertAfter(
        source, "        r[0].x = texel.w; r[0].y = texel.z; r[0].z = texel.y; r[0].w = texel.x; \n    }\n",
        "    r[1] *= g_lighting.z; r[4] *= g_lighting.z;  // bloom strength\n"
        "    r[0] = p ? lerp(r[2].zwyx, r[0], g_lighting.w) : r[0] * g_lighting.w;  // blur strength\n");
    // saturate((depth - c4.x)^2 * c255.x * c5.x) is how sharp a pixel is: 0 blurred, 1 sharp.
    const bool depthOfField = insertAfter(
        source, "        float4 v = XMul((r[0]).xxxx, (c[5]).xxxx);\n        v = saturate(v);\n",
        "        v = 1.0 - g_alphaTest.w * (1.0 - v);  // depth of field strength\n");
    return effects && depthOfField ? source : std::string();
}

std::string withCoverage(const std::string& hlsl) {
    std::string source = hlsl;
    static const std::string kTest = "    if (!alphaPass) discard;\n";
    const size_t at = source.find(kTest);
    if (at == std::string::npos) return {};
    // How far alpha is past the reference, in pixels. The reference as bias keeps solid and empty
    // areas as the test left them, and centers the soft edge on the usual references around 0.5.
    source.replace(at, kTest.size(),
                   "    float slope = clamp(fwidth(oC[0].w), 1.0 / 4096.0, 1.0);\n"
                   "    float covered = round(saturate((oC[0].w - reference) / slope + reference) * g_alphaTest.z);\n"
                   "    if (covered < 1.0) discard;\n");
    if (!insertAfter(source, "    float4 color[4] : SV_Target0;\n", "    uint coverage : SV_Coverage;\n")) return {};
    if (!insertAfter(source, "    output.color = oC;\n", "    output.coverage = (1u << uint(covered)) - 1u;\n")) return {};
    return source;
}

namespace {

// How much of a surface is in shadow (0 to 1), from the shadow map drawn g_alphaTest.w times finer
// than its 1024 texels. The title's own filter spans about 3 of those texels: on a finer map it would
// shrink to a hard, jagged edge. This one averages the depth tests over a square with soft sides, 2
// original texels wide at 2x and 1.5 at 4x, and never narrower than the screen's own pixels.
constexpr const char* kFineShadow = R"(
static float2 g_shadowUv = 0.0, g_shadowPixel = 0.0;
static float g_shadowReference = 0.0, g_shadowFade = 0.0;

float FineShadow(Texture2D map, SamplerState state, float2 size, float2 scale, uint swizzle) {
    // Half its width in texels, each way of the map: 4 x 4 pairs of texels reach 3. Wider ones take
    // every second, third or fourth pair of a fixed grid, so neighboring pixels read the same texels.
    float2 reach = max(min(g_alphaTest.w, 3.0), g_shadowPixel * size * 0.75);
    float2 cell = clamp(ceil(reach / 3.0), 1.0, 4.0), radius = min(reach / cell, 3.0);
    float2 position = g_shadowUv * size, first = (floor((position - 1.0) / (2.0 * cell)) - 1.0) * 2.0 * cell;
    float sum = 0.0, total = 0.0;
    [unroll] for (int y = 0; y < 4; ++y) {
        [unroll] for (int x = 0; x < 4; ++x) {
            float2 texel = first + float2(x, y) * 2.0 * cell;
            float2 uv = (texel + 1.0) / size * scale;
            float4 depth = (swizzle & 7) == 1 ? map.GatherGreen(state, uv) : map.GatherRed(state, uv);
            float4 shaded = float4(g_shadowReference <= (1.0 - depth) * g_shadowFade);
            float4 wide = saturate(radius.x + 0.5 - abs(texel.x + float4(0.5, 1.5, 1.5, 0.5) - position.x) / cell.x);
            float4 high = saturate(radius.y + 0.5 - abs(texel.y + float4(1.5, 1.5, 0.5, 0.5) - position.y) / cell.y);
            sum += dot(shaded, wide * high);
            total += dot(wide, high);
        }
    }
    return sum / total;
}

// How close a caster stands to this place, whatever the light's side: dark where a foot meets the
// ground, which is too thin for the map to always show. g_lighting.w: the reference's change a game unit, inverted.
static float g_shadowAmount = 0.0;  // kept for the wet floors
float ContactShadow(Texture2D map, SamplerState state, float2 size, float2 scale, uint swizzle) {
    if (g_lighting.w <= 0.0) return 0.0;
    float cell = ceil(g_alphaTest.w * 0.5), sum = 0.0, total = 0.0;
    float2 position = g_shadowUv * size, first = (floor((position - 1.0) / (2.0 * cell)) - 1.0) * 2.0 * cell;
    [unroll] for (int y = 0; y < 4; ++y) {
        [unroll] for (int x = 0; x < 4; ++x) {
            float2 texel = first + float2(x, y) * 2.0 * cell;
            float2 uv = (texel + 1.0) / size * scale;
            float4 depth = (swizzle & 7) == 1 ? map.GatherGreen(state, uv) : map.GatherRed(state, uv);
            float4 near = saturate(1.4 - abs(g_shadowReference - (1.0 - depth) * g_shadowFade) * g_lighting.w / 10.0);
            float4 dx = (texel.x + float4(0.5, 1.5, 1.5, 0.5) - position.x) / cell;
            float4 dy = (texel.y + float4(1.5, 1.5, 0.5, 0.5) - position.y) / cell;
            float4 weight = saturate(1.0 - (dx * dx + dy * dy) / 9.0);
            sum += dot(near, weight);
            total += dot(weight, 1.0);
        }
    }
    return smoothstep(0.0, 0.45, sum / total);
}

Texture2D<float> g_shadowMask : register(t24);  // xenos_backend kShadowMaskShader
float CharacterShadow(Texture2D map, SamplerState state, float2 size, float2 scale, uint swizzle) {
    // Most ground has no caster between it and the light: the four places around it tell.
    int2 at = int2(floor(g_shadowUv * 64.0 - 0.5));
    float4 most = float4(g_shadowMask.Load(int3(clamp(at, 0, 63), 0)), g_shadowMask.Load(int3(clamp(at + int2(1, 0), 0, 63), 0)),
                         g_shadowMask.Load(int3(clamp(at + int2(0, 1), 0, 63), 0)), g_shadowMask.Load(int3(clamp(at + 1, 0, 63), 0)));
    float nearest = max(max(most.x, most.y), max(most.z, most.w)) - 1.0 + 1e-6;
    bool known = min(min(most.x, most.y), min(most.z, most.w)) > 0.0 && g_shadowFade <= 0.0 && (swizzle & 7) == 1;
    float contact = g_lighting.w > 0.0 ? 14.0 / g_lighting.w : 0.0;  // how far ContactShadow looks
    float shadow = 0.0;
    [branch] if (!known || g_shadowReference <= (1.0 - nearest) * g_shadowFade + contact) {
        shadow = FineShadow(map, state, size, scale, swizzle);
        [branch] if (shadow < 1.0) shadow = max(shadow, ContactShadow(map, state, size, scale, swizzle));
    }
    return shadow;
}

)";

}  // namespace

std::string fineShadows(const std::string& hlsl, const xenos::ShaderInfo& info) {
    // All of the title's 20 receivers share this filter: 13 taps around one position, lit where
    // "reference > (1 - depth) * fade", their weighted average, and its limit (the darkest a shadow gets).
    // The position, reference and fade are kept as they pass; the average is replaced, and the limit
    // (0.3) raised to g_lighting.z ([graphics] shadow_darkness).
    static const std::regex reference(R"(float4 v = float4\(\((r\[\d+\])\)\.(\w)\2\2\2 > \(r\[)");
    static const std::regex fade(R"(float4 v = XMul\(\(r\[\d+\]\)\.\w+, \((r\[\d+\])\)\.(\w)\2\2\2\);)");
    static const std::regex limited(
        R"(float4 v = \(\((r\[\d+\])\)\.(\w)\2\2\2 > 0\.0\) \? \((r\[\d+\])\)\.(\w)\4\4\4 : \((c\[\d+\])\)\.(\w)\6\6\6;)");
    for (size_t slot = 0; slot < info.textures.size(); ++slot) {
        if (info.textures[slot].fetchConstant != 8) continue;
        const std::string number = std::to_string(slot), size = " / g_textureSize[" + number + "].xy;";
        int taps = 0;
        size_t first = std::string::npos, last = 0;
        for (size_t at = 0; (at = hlsl.find(size, at)) != std::string::npos; at += size.size(), ++taps) {
            if (!taps) first = hlsl.rfind("uv += ", at);
            last = at;
        }
        const std::string scaleLine = "uv *= ";
        const size_t scaleAt = first == std::string::npos ? first : hlsl.find(scaleLine, first);
        if (taps != 12 || scaleAt == std::string::npos) return {};
        const size_t scaleEnd = hlsl.find(';', scaleAt);
        const std::string scale = hlsl.substr(scaleAt + scaleLine.size(), scaleEnd - scaleAt - scaleLine.size());

        // What most of the matches after the taps compare with or multiply by, and where that is first done
        // (a later one may use the register again for something else).
        const auto common = [&](const std::regex& pattern, int least, size_t& where) {
            std::map<std::string, std::pair<int, size_t>> found;
            for (std::sregex_iterator it(hlsl.begin() + last, hlsl.end(), pattern), end; it != end; ++it) {
                auto& [count, at] = found[(*it)[1].str() + "." + (*it)[2].str()];
                if (!count++) at = last + size_t(it->position());
            }
            std::string best;
            int most = least - 1;
            for (const auto& [name, use] : found)
                if (use.first > most) best = name, most = use.first, where = use.second;
            return best;
        };
        size_t referenceAt = 0, fadeAt = 0;
        const std::string referenceName = common(reference, 6, referenceAt), fadeName = common(fade, 4, fadeAt);
        std::smatch match;
        if (referenceName.empty() || fadeName.empty() ||
            !std::regex_search(hlsl.begin() + std::max(referenceAt, fadeAt), hlsl.end(), match, limited)) return {};
        const size_t limitAt = std::max(referenceAt, fadeAt) + size_t(match.position());

        const std::string map = "t" + number + ", s" + number + ", g_textureSize[" + number + "].xy * g_alphaTest.w, " + scale +
                                ", g_textureSwizzle[" + std::to_string(slot / 4) + "][" + std::to_string(slot % 4) + "]";
        // From the back, so the earlier places stay valid.
        std::string source = hlsl;
        source.replace(limitAt, size_t(match.length()),
                       "float4 v = (CharacterShadow(" + map + ") * max((" + match[5].str() + ")." +
                           match[6].str() + ", g_lighting.z)).xxxx; g_shadowAmount = v.x;");
        const std::pair<size_t, std::string> keep[] = {{referenceAt, "g_shadowReference = " + referenceName + ";\n"},
                                                       {fadeAt, "g_shadowFade = " + fadeName + ";\n"}};
        const int later = referenceAt > fadeAt ? 0 : 1;
        source.insert(keep[later].first, keep[later].second);
        source.insert(keep[1 - later].first, keep[1 - later].second);
        source.insert(first, "g_shadowUv = uv;\ng_shadowPixel = fwidth(uv);\n");
        const size_t main = source.find("PixelOutput main(");
        if (main == std::string::npos) return {};
        source.insert(main, kFineShadow);
        return source;
    }
    return {};
}

bool picksPicture(const std::string& vertexHlsl) {
    static const std::regex offset(R"(\+ \(c\[28\]\)\.xyyy;\s+float s = ps;\s+o\[1\]\.xy = v\.xy;)");
    return std::regex_search(vertexHlsl, offset);
}

std::string blendPictures(const std::string& hlsl) {
    // Reads at the interpolated position, before the shader uses its register for something else.
    static const std::regex read(R"((float2 uv = r\[1\]\.xy;\s+uv \*= ([^;]+);\s+float4 texel = )(t\d+)\.Sample\((s\d+), uv\);)");
    static const std::regex written(R"(\n\s+r\[1\]\.\w+ = )");
    std::smatch first;
    if (!std::regex_search(hlsl, first, written)) return {};
    const auto end = hlsl.begin() + first.position();
    std::string source;
    auto from = hlsl.begin();
    for (std::sregex_iterator it(hlsl.begin(), end, read), none; it != none; ++it) {
        const std::smatch& m = *it;
        source.append(from, m[0].first);
        source += m[1].str() + "lerp(" + m[3].str() + ".Sample(" + m[4].str() + ", uv), " + m[3].str() + ".Sample(" + m[4].str() +
                  ", uv + g_pictureFade.xy * " + m[2].str() + "), g_pictureFade.z);";
        from = m[0].second;
    }
    if (source.empty()) return {};
    source.append(from, hlsl.end());
    // After the last member of SharedConstants; only this variant knows it.
    const size_t member = source.find("float4 g_lighting;");
    const size_t close = member == std::string::npos ? member : source.find("\n};", member);
    if (close == std::string::npos) return {};
    source.insert(close, "\n    float4 g_pictureFade;");
    return source;
}

bool litCharacter(const std::string& vertexHlsl) {
    // Skinned (a bone matrix by index), and lit by the main light (c10) and the back light (c14).
    return vertexHlsl.find(") + a0, 0, 255)]") != std::string::npos && vertexHlsl.find("(-c[10])") != std::string::npos &&
           vertexHlsl.find("(-c[14])") != std::string::npos;
}

namespace {
constexpr const char* kCharacterDetail = R"(
cbuffer VertexConstants : register(b2) { float4 g_vertex[256]; };
Texture2DArray g_surfaceDetail : register(t20);  // surface_maps.h
SamplerState g_surfaceSampler : register(s13);
static const float kReliefHeight = 3.0;  // game units, at 100%
static const float kSheen = 0.07;        // what the bumps of black cloth reflect


float ReliefHeight(Texture2D map, SamplerState state, float2 uv, float2 dx, float2 dy) {
    return dot(map.SampleGrad(state, uv, dx, dy).rgb, 1.0 / 3.0);
}
// How much brighter or darker the bumps make this pixel, from the title's own lights.
float Relief(Texture2D map, SamplerState state, float2 uv, float4 pixel, float3 color) {
    // The position in view space, back through the viewport and the title's view-projection matrix (c0-c3).
    float3 right = float3(g_vertex[0].x, g_vertex[1].x, g_vertex[2].x), up = float3(g_vertex[0].y, g_vertex[1].y, g_vertex[2].y);
    float3 ahead = float3(g_vertex[0].w, g_vertex[1].w, g_vertex[2].w);
    float px = length(right), py = length(up);
    float2 ndc = float2(pixel.x * g_detail.y - 1.0, 1.0 - pixel.y * g_detail.z);
    float3 P = float3((ndc - g_positionOffset.xy) / g_positionScale.xy / float2(px, py), 1.0) * pixel.w;
    float3 Px = ddx(P), Py = ddy(P);
    float2 dx = ddx(uv), dy = ddy(uv), size;
    map.GetDimensions(size.x, size.y);
    // Slopes of the brightness, relative to it, over a texel or a pixel, whichever is wider.
    float2 reach = max(1.0 / size, 0.5 * (abs(dx) + abs(dy)));
    float l = ReliefHeight(map, state, uv - float2(reach.x, 0), dx, dy), r = ReliefHeight(map, state, uv + float2(reach.x, 0), dx, dy);
    float t = ReliefHeight(map, state, uv - float2(0, reach.y), dx, dy), b = ReliefHeight(map, state, uv + float2(0, reach.y), dx, dy);
    float level = 0.25 * (l + r + t + b) + 0.08;
    float2 slope = float2(r - l, b - t) / (2.0 * reach * level);
    // The bumped normal from screen derivatives (Mikkelsen's surface gradient).
    float3 N = cross(Px, Py);
    if (dot(N, N) <= 0.0) return 1.0;
    N = normalize(N);
    if (dot(N, P) > 0.0) N = -N;
    float3 R1 = cross(Py, N), R2 = cross(N, Px);
    float area = dot(Px, R1);
    if (abs(area) < 1e-12) return 1.0;
    float3 gradient = (dot(slope, dx) * R1 + dot(slope, dy) * R2) / area;
    // Painted lines and folds have steep steps: no slope gets past 45 degrees.
    gradient *= kReliefHeight * g_detail.x;
    gradient /= 1.0 + length(gradient);
    // Skin stays smooth: painted pores and features make bad bumps.
    float high = max(color.r, max(color.g, color.b)), low = min(color.r, min(color.g, color.b));
    float saturation = (high - low) / max(high, 1e-3);
    float skin = float(color.r >= color.g && color.g >= color.b) * smoothstep(0.12, 0.25, saturation) *
                 (1.0 - smoothstep(0.6, 0.75, saturation)) * smoothstep(0.2, 0.35, high);
    // Remastered surfaces: woven cloth, its threads the same size everywhere on the body.
    float weave = 1.0, uvArea = dx.x * dy.y - dx.y * dy.x;
    if (g_detail.w > 0.0 && abs(uvArea) > 1e-14) {
        float3 U = (Px * dy.y - Py * dx.y) / uvArea, V = (Py * dx.x - Px * dy.x) / uvArea;
        float lu = length(U), lv = length(V), level = log2(sqrt(lu * lv)) + 0.37, whole = floor(level);
        float scale = exp2(whole - 0.37) / 36.0, blend = smoothstep(0.25, 0.75, level - whole);
        float4 cloth = lerp(g_surfaceDetail.SampleGrad(g_surfaceSampler, float3(uv * scale, 3), float3(dx * scale, 0), float3(dy * scale, 0)),
                            g_surfaceDetail.SampleGrad(g_surfaceSampler, float3(uv * scale * 2.0, 3), float3(dx * scale * 2.0, 0), float3(dy * scale * 2.0, 0)), blend);
        float amount = g_detail.w * (1.0 - skin);
        gradient += 1.6 * amount * ((cloth.x - 0.502) * U / lu + (cloth.y - 0.502) * V / lv);
        weave = 1.0 + 1.6 * amount * (cloth.z - 0.502);
    }
    float3 bumped = normalize(N - gradient);
    // The title's diffuse light, before and after: ambient, main and back light.
    float3 sun = -g_vertex[10].xyz, back = -g_vertex[14].xyz;
    sun = float3(dot(sun, right) / px, dot(sun, up) / py, dot(sun, ahead));
    back = float3(dot(back, right) / px, dot(back, up) / py, dot(back, ahead));
    const float3 kLuma = float3(0.299, 0.587, 0.114);
    float ambient = dot(g_vertex[9].xyz, kLuma), main = dot(g_vertex[11].xyz * g_vertex[16].xyz, kLuma);
    float reverse = dot(g_vertex[15].xyz * g_vertex[16].xyz, kLuma);
    float before = ambient + main * saturate(dot(N, sun)) + reverse * saturate(dot(N, back));
    float after = ambient + main * saturate(dot(bumped, sun)) + reverse * saturate(dot(bumped, back));
    return weave * lerp(clamp((after + 0.02) / (before + 0.02), 0.4, 2.0), 1.0, 0.85 * skin);
}

)";
}  // namespace

std::string characterDetail(const std::string& hlsl, const xenos::ShaderInfo& info) {
    // The color texture is fetch constant 2, read once at the first interpolator.
    for (size_t slot = 0; slot < info.textures.size(); ++slot) {
        if (info.textures[slot].fetchConstant != 2) continue;
        const std::string number = std::to_string(slot);
        const std::regex read(R"(float2 uv = r\[0\]\.xy;\s+uv \*= ([^;]+);\s+float4 texel = t)" + number + R"(\.Sample\(s)" +
                              number + R"(, uv\);\s+texel = ApplySwizzle\([^;]+\);\n)");
        std::smatch match;
        if (!std::regex_search(hlsl, match, read)) return {};
        std::string source = hlsl;
        source.insert(size_t(match.position() + match.length()),
                      "texel.rgb = max((texel.rgb + kSheen) * Relief(t" + number + ", s" + number + ", uv, input.position, texel.rgb) - kSheen, 0.0);\n");
        const size_t main = source.find("PixelOutput main(");
        const size_t member = source.find("float4 g_lighting;");
        const size_t close = member == std::string::npos ? member : source.find("\n};", member);
        if (close == std::string::npos || main == std::string::npos) return {};
        source.insert(main, kCharacterDetail);
        source.insert(close, "\n    float4 g_pictureFade;\n    float4 g_detail;");
        return source;
    }
    return {};
}

namespace {
constexpr const char* kSurface = R"(
Texture2DArray g_surfaceDetail : register(t20);
Texture2D g_surfaceMaterial : register(t21);
SamplerState g_surfaceSampler : register(s13);
struct Surface {
    float2 slope;   // against the title's tangent and bitangent
    float tone;     // lighter or darker than the title's color
    float sheen;    // the lanterns' light mirrored in it
    float lamp;     // how much of the baked light the bumps catch
    float3 T, B;    // the title's tangent and bitangent
    float2 wet;     // wet floors: water that can stand here, a film of it
};
// (Three part gradients: Linux's compiler, vkd3d-shader, wants them for arrays; Windows' takes either.)
// A detail map at the size it has in the world, between two sizes a factor of two apart.
float4 SurfaceDetail(float layer, float2 uv, float2 dx, float2 dy, float2 scale, float blend, float tile, bool turned) {
    if (turned) uv = uv.yx, dx = dx.yx, dy = dy.yx, scale = scale.yx;
    scale /= tile;
    float4 fine = g_surfaceDetail.SampleGrad(g_surfaceSampler, float3(uv * scale, layer), float3(dx * scale, 0), float3(dy * scale, 0));
    float4 finer = g_surfaceDetail.SampleGrad(g_surfaceSampler, float3(uv * scale * 2.0, layer), float3(dx * scale * 2.0, 0), float3(dy * scale * 2.0, 0));
    float4 d = lerp(fine, finer, blend);
    d.xy = (d.xy - 0.502) * 4.0, d.z = (d.z - 0.502) * 2.0;
    if (turned) d.xy = d.yx;
    return d;
}
Surface SurfaceOf(SamplerState colorState, float2 uv, Texture2D lightMap, SamplerState lightState, float2 lightUv,
                  float2 bumpUv, float3 N, float3 eye, float3 place) {
    Surface s;
    s.slope = 0.0, s.tone = 1.0, s.sheen = 0.0, s.lamp = 1.0, s.T = s.B = 0.0, s.wet = 0.0;
    // How the picture lies on the surface: the way and length of one of it along u and along v.
    // (`place` is a fixed point minus the position; the way to the eye arrives normalized, so it has no lengths.)
    float3 Px = -ddx(place), Py = -ddy(place);
    float2 dx = ddx(uv), dy = ddy(uv), lx = ddx(lightUv), ly = ddy(lightUv), bx = ddx(bumpUv), by = ddy(bumpUv);
    float area = dx.x * dy.y - dx.y * dy.x, lightArea = lx.x * ly.y - lx.y * ly.x, bumpArea = bx.x * by.y - bx.y * by.x;
    float4 material = g_surfaceMaterial.Sample(colorState, uv);
    if (abs(area) < 1e-14 || abs(bumpArea) < 1e-14 || dot(material, 1.0) < 0.02) return s;
    float3 T = normalize((Px * by.y - Py * bx.y) / bumpArea), B = normalize((Py * bx.x - Px * by.x) / bumpArea);
    s.T = T, s.B = B;
    // Earth and stone take puddles, wood a thin film. (Plain earth counts as plaster; only level places get wet.)
    s.wet = saturate(material.z + material.w + float2(0.0, 0.8) * (material.x + material.y));
    [branch] if (g_surface.x <= 0.0) return s;  // only the wet floors are on
    float3 U = (Px * dy.y - Py * dx.y) / area, V = (Py * dx.x - Px * dy.x) / area;
    float lu = length(U), lv = length(V);
    float stretch = exp2(0.5 * clamp(round(log2(lu / lv)), -4.0, 4.0));
    float level = log2(sqrt(lu * lv)) + 0.37, whole = floor(level), blend = smoothstep(0.25, 0.75, level - whole);
    float2 scale = exp2(whole - 0.37) * float2(stretch, 1.0 / stretch);

    float4 d = 0.0;
    float total = 0.0;
    if (material.x > 0.02) d += material.x * SurfaceDetail(0, uv, dx, dy, scale, blend, 110.0, false), total += material.x;
    if (material.y > 0.02) d += material.y * SurfaceDetail(0, uv, dx, dy, scale, blend, 110.0, true), total += material.y;
    if (material.z > 0.02) d += material.z * SurfaceDetail(1, uv, dx, dy, scale, blend, 190.0, false), total += material.z;
    if (material.w > 0.02) d += material.w * SurfaceDetail(2, uv, dx, dy, scale, blend, 150.0, false), total += material.w;
    float amount = g_surface.x * saturate(total);
    // The title's normal is turned with the object, the rest here is not: use it where the two agree.
    eye = normalize(eye), N = normalize(N);
    float3 face = normalize(cross(Px, Py));
    if (dot(face, eye) < 0.0) face = -face;
    N = dot(N, face) > 0.7 ? N : face;
    float3 slope = d.x * U / lu + d.y * V / lv;
    s.slope = 0.55 * amount * float2(dot(slope, T), dot(slope, B));
    s.tone = max(0.25, 1.0 + 1.15 * amount * d.z);

    // Where the baked light comes from: it grows towards its lantern.
    float3 toLamp = 0.0;
    float baked = 0.0;
    if (abs(lightArea) > 1e-14) {
        float3 LU = (Px * ly.y - Py * lx.y) / lightArea, LV = (Py * lx.x - Px * ly.x) / lightArea;
        float2 size;
        lightMap.GetDimensions(size.x, size.y);
        float2 reach = 6.0 / size;
        float l = lightMap.SampleLevel(lightState, lightUv - float2(reach.x, 0), 0).g, r = lightMap.SampleLevel(lightState, lightUv + float2(reach.x, 0), 0).g;
        float t = lightMap.SampleLevel(lightState, lightUv - float2(0, reach.y), 0).g, b = lightMap.SampleLevel(lightState, lightUv + float2(0, reach.y), 0).g;
        baked = 0.25 * (l + r + t + b);
        float3 growth = (r - l) / (2.0 * reach.x) * LU / max(dot(LU, LU), 1e-9) + (b - t) / (2.0 * reach.y) * LV / max(dot(LV, LV), 1e-9);
        toLamp = growth * 60.0 / (baked + 0.12);
        toLamp *= smoothstep(0.08, 0.35, length(toLamp));
        toLamp /= 1.0 + length(toLamp);
    }
    float3 bumped = normalize(N - 0.55 * amount * slope);
    float3 toLight = normalize(N * 0.75 + toLamp);
    s.lamp = lerp(1.0, clamp(saturate(dot(bumped, toLight)) / max(saturate(dot(N, toLight)), 0.25), 0.55, 1.6), saturate(3.0 * length(toLamp) + 0.25));
    float3 between = normalize(eye + toLight);
    float glossy = amount * d.w;
    float mirrored = pow(saturate(dot(bumped, between)), 28.0) * 0.5 + pow(1.0 - saturate(dot(bumped, eye)), 4.0) * 0.45;
    s.sheen = glossy * mirrored * saturate(baked * 1.6);
    return s;
}
)";

// Wet floors ([graphics] wet_floors), in the same variant: level ground mirrors the last finished picture.
constexpr const char* kWet = R"(
Texture2D g_wetScene : register(t22);        // the last picture before the HUD, with mips
Texture2D<float> g_wetDepth : register(t23); // how far away what it shows is
SamplerState g_wetSampler : register(s14);
float WetHash(float2 p) { p = frac(p * float2(0.1031, 0.1030)); p += dot(p, p.yx + 33.33); return frac((p.x + p.y) * p.x); }
float WetNoise(float2 p) {
    float2 cell = floor(p), f = p - cell;
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(WetHash(cell), WetHash(cell + float2(1, 0)), f.x),
                lerp(WetHash(cell + float2(0, 1)), WetHash(cell + 1.0), f.x), f.y);
}
// Where a place in the world was in that picture: uv times w, w.
float3 WetPlace(float4 at) {
    float3 clip = float3(dot(g_wetPicture[0], at), dot(g_wetPicture[1], at), dot(g_wetPicture[2], at));
    return float3(clip.xy * float2(0.5, -0.5) + (0.5 + float2(0.5 / 1280.0, 0.5 / 720.0)) * clip.z, clip.z);
}
// Not filtered: between an outline and what is behind it there is nothing to hit.
float WetDepth(float2 uv, uint2 size) { return g_wetDepth.Load(int3(min(uint2(saturate(uv) * size), size - 1), 0)); }
// What a ray from P along R meets there; a: how sure. Steps of even length across the picture.
float4 WetMirror(float3 P, float3 R, float rough) {
    float3 from = WetPlace(float4(P, 1.0)), way = WetPlace(float4(R, 0.0));
    float reach = way.z < 0.0 ? min(3000.0, (from.z - 5.0) / -way.z) : 3000.0;
    float3 to = from + way * reach;
    // uv and 1 / distance change evenly along the ray's line in the picture.
    float3 a = float3(from.xy, 1.0) / from.z, b = float3(to.xy, 1.0) / to.z, d = b - a;
    float2 leaves = (step(0.0, d.xy) - a.xy) / (abs(d.xy) < 1e-6 ? 1e-6 : d.xy);
    float last = saturate(min(leaves.x, leaves.y)), before = 0.0, found = -1.0, was = from.z;
    uint2 size;
    g_wetDepth.GetDimensions(size.x, size.y);
    [loop] for (int i = 1; i <= 40; ++i) {
        float k = i / 40.0, s = last * k * (0.4 + 0.6 * k);
        float3 at = a + d * s;
        float z = 1.0 / at.z, behind = z - WetDepth(at.xy, size);
        if (behind > 0.0 && behind < 22.0 + 1.5 * abs(z - was)) { found = s; break; }
        before = s, was = z;
    }
    // Nothing there: the dim light of that part of the picture.
    float3 color = g_wetScene.SampleLevel(g_wetSampler, (a + d * last).xy, 7.0).rgb * 0.55;
    if (found < 0.0) return float4(color, 0.0);
    [unroll] for (int j = 0; j < 4; ++j) {
        float middle = 0.5 * (before + found);
        float3 at = a + d * middle;
        if (1.0 / at.z > WetDepth(at.xy, size)) found = middle; else before = middle;
    }
    float2 uv = (a + d * found).xy, edge = smoothstep(0.0, 0.08, min(uv, 1.0 - uv));
    float away = reach * found * from.z / ((1.0 - found) * to.z + found * from.z);
    float sure = edge.x * edge.y * (1.0 - smoothstep(0.6, 1.0, away / 3000.0));
    float3 seen = g_wetScene.SampleLevel(g_wetSampler, uv, rough * log2(1.0 + away / 25.0)).rgb;
    return float4(lerp(color, seen, sure), sure);
}
// The weather on the ground ([weather]): what lies open to the sky gets wet or white.
Texture2D<float> g_roofs : register(t26);
float3 WeatherPlace(float4 pixel) {
    float4 at = float4((pixel.x * g_wet.z - 1.0) * pixel.w, (1.0 - pixel.y * g_wet.w) * pixel.w, pixel.w, 1.0);
    return float3(dot(g_wetWorld[0], at), dot(g_wetWorld[1], at), dot(g_wetWorld[2], at));
}
float WeatherOpen(float3 P) {
    if (g_roofAt.w <= 0.0) return 1.0;
    // Some blows in under a roof's edge, unevenly.
    float2 at = (P.xz + 26.0 * (float2(WetNoise(P.xz / 24.0), WetNoise(P.zx / 24.0 + 9.0)) - 0.5) - g_roofAt.xy) * g_roofAt.z - 0.5;
    float2 cell = floor(at), f = at - cell, size;
    g_roofs.GetDimensions(size.x, size.y);
    if (any(cell < 0.0) || any(cell + 1.0 >= size)) return 1.0;
    int2 c = int2(cell);
    float height = P.y + 15.0;
    float4 open = step(float4(g_roofs.Load(int3(c, 0)), g_roofs.Load(int3(c + int2(1, 0), 0)),
                              g_roofs.Load(int3(c + int2(0, 1), 0)), g_roofs.Load(int3(c + 1, 0))), height);
    return lerp(lerp(open.x, open.y, f.x), lerp(open.z, open.w, f.x), f.y);
}
// How much of a place is white.
float SnowOn(float4 pixel, float3 N) {
    float3 P = WeatherPlace(pixel), face = normalize(cross(ddx(P), ddy(P)) + 1e-9), eye = float3(g_wetWorld[0].w, g_wetWorld[1].w, g_wetWorld[2].w) - P;
    if (dot(face, eye) < 0.0) face = -face;
    N = normalize(N + 1e-9);
    float up = dot(N, face) > 0.7 ? N.y : face.y;
    float much = g_weather.y * smoothstep(0.35, 0.80, up) * WeatherOpen(P);
    float uneven = 0.55 * WetNoise(P.xz / 95.0 + P.y / 60.0) + 0.30 * WetNoise(P.xz / 27.0 + 3.0) + 0.15 * WetNoise(P.xz / 6.0);
    return smoothstep(uneven - 0.16, uneven + 0.16, much * 1.25 - 0.06);
}
// The rings of raindrops in standing water, as a slope.
float2 Ripples(float2 at, float away) {
    float2 slope = 0.0;
    float fade = 1.0 - smoothstep(500.0, 1100.0, away);
    [branch] if (fade <= 0.0) return slope;
    [unroll] for (int layer = 0; layer < 3; ++layer) {
        float size = 34.0 + 13.0 * layer;
        float2 p = at / size + float(layer) * 5.17, cell = floor(p);
        float own = WetHash(cell + 11.0), turn = g_weather.z * (0.9 + 0.5 * own) + own * 9.0, age = frac(turn);
        float2 from = p - cell - 0.3 - 0.4 * float2(WetHash(cell + floor(turn) * 0.37), WetHash(cell.yx + floor(turn) * 0.53 + 5.0));
        float reach = length(from), phase = (reach - 0.30 * age) * 42.0;
        slope += from / max(reach, 0.01) * sin(phase) * exp(-phase * phase * 0.035) * (1.0 - age) * (1.0 - age) * step(own, 0.15 + g_weather.w);
    }
    return slope * fade;
}
float3 Wet(float3 color, Surface surface, float2 bump, float tone, float4 pixel, float3 air, float3 round) {
    float4 at = float4((pixel.x * g_wet.z - 1.0) * pixel.w, (1.0 - pixel.y * g_wet.w) * pixel.w, pixel.w, 1.0);
    float3 P = float3(dot(g_wetWorld[0], at), dot(g_wetWorld[1], at), dot(g_wetWorld[2], at));
    float3 eye = float3(g_wetWorld[0].w, g_wetWorld[1].w, g_wetWorld[2].w) - P, face = cross(ddx(P), ddy(P));
    float away = length(eye);
    eye /= away;
    face = normalize(dot(face, eye) < 0.0 ? -face : face);
    // The title's own normal is smooth across the ground's triangles. (It turns with the object: only where the two agree.)
    round = normalize(round + 1e-9);
    if (dot(round, face) > 0.8) face = round;
    float level = smoothstep(0.88, 0.97, face.y) * (1.0 - smoothstep(3000.0, 5000.0, away));
    float soaked = g_weather.x > 0.0 ? g_weather.x * WeatherOpen(P) : 0.0, amount = max(g_wet.x, 0.85 * soaked);
    color *= 1.0 - 0.22 * soaked * (1.0 - level);  // walls and slopes only get darker
    float2 wet = surface.wet * level * amount;
    [branch] if (wet.y < 0.01) return color;
    // Water stands in the low places, and the dark of a texture is mostly its seams and hollows.
    float ground = 0.62 * WetNoise(P.xz / 210.0) + 0.27 * WetNoise(P.xz / 83.0 + 17.0) + 0.11 * WetNoise(P.xz / 31.0 + 5.0);
    float puddle = wet.x * smoothstep(0.44, 0.52, ground + 0.22 * (0.30 - tone) + 0.06 * (amount - 0.5));
    float3 slope = (surface.T * bump.x + surface.B * bump.y) * lerp(0.10, 0.008, puddle);
    if (soaked > 0.05 && g_weather.w > 0.0) slope.xz += Ripples(P.xz, away) * soaked * (0.03 + 0.09 * puddle);
    float3 N = normalize(face + slope * (1.0 - smoothstep(600.0, 2500.0, away)));
    float3 R = reflect(-eye, N);
    R = normalize(float3(R.x, max(R.y, 0.02), R.z));
    float4 mirror = WetMirror(P + face * 1.5, R, lerp(0.75, 0.22, puddle));
    float grazing = 1.0 - saturate(dot(N, eye));
    float much = lerp(0.35, 1.0, grazing * grazing) * lerp(0.6 * wet.y, 1.0, puddle);
    // Wet ground is darker; light adds up as light, not as the picture's numbers.
    color *= 1.0 - 0.30 * max(puddle, 0.5 * wet.y);
    float3 light = pow(mirror.rgb, 1.7) * 1.2 * air * WET_SHADE;
    return sqrt(max(color * color * (1.0 - 0.5 * much) + light * much, 0.0));
}

)";
}  // namespace

std::string remasteredSurface(const std::string& hlsl, const xenos::ShaderInfo& info) {
    // The world's lit shaders share their vertex shader's outputs: color at r1.xy (fetch constant 2), light map at
    // r1.zw (7), normal map at r2.xy (4), normal r4, the way to the eye r5 and the impact light minus the position r8.
    int color = -1, normal = -1, light = -1;
    for (size_t slot = 0; slot < info.textures.size(); ++slot) {
        const uint32_t constant = info.textures[slot].fetchConstant;
        if (constant == 2) color = int(slot);
        if (constant == 4) normal = int(slot);
        if (constant == 7) light = int(slot);
    }
    if (color < 0 || light < 0 || info.textures.size() > 13) return {};
    std::string source = hlsl;
    // Plain earth has no normal map, and other outputs: normal r0, the way to the eye r2, the impact light minus the
    // position r5, the air between r7.
    const bool plain = normal < 0;
    if (plain && source.find("XDot3((r[5]).zxyy, (r[5]).zxyy)") == std::string::npos) return {};
    const auto after = [&](int slot, const char* at, const std::string& code) {
        const std::string number = std::to_string(slot);
        const std::regex read(R"(float2 uv = r\[)" + std::string(at) + R"(;\s+uv \*= [^;]+;\s+float4 texel = t)" + number +
                              R"(\.Sample\(s)" + number + R"(, uv\);\s+texel = ApplySwizzle\([^;]+\);\n(\s+texel\.rgb \+= [^;]+;\n)?)");
        std::smatch match;
        if (!std::regex_search(source, match, read)) return false;
        source.insert(size_t(match.position() + match.length()), code);
        return true;
    };
    if (!after(color, R"(1\]\.xy)", "wetTone = dot(texel.rgb, 1.0 / 3.0);\n// Seams and dark stains do not shine.\ntexel.rgb = texel.rgb * surface.tone + surface.sheen * smoothstep(0.02, 0.45, dot(texel.rgb, 1.0 / 3.0)) * (1.0 - snow);\ntexel.rgb = lerp(texel.rgb, snowColor, snow);\n") ||
        !after(light, R"(1\]\.zw)", "texel.rgb *= surface.lamp;\n") ||
        (!plain && !after(normal, R"(2\]\.xy)",
               "{ float3 n = texel.xyz * 2.0 - 1.0; n = normalize(float3((n.xy / max(n.z, 0.2) - surface.slope) * (1.0 - 0.7 * snow), 1.0)); wetBump = n.xy; texel.xyz = n * 0.5 + 0.5; }\n")))
        return {};
    const std::string start = "float4 oDepth = input.position.zzzz";
    const size_t begin = source.find(start);
    if (begin == std::string::npos) return {};
    const std::string c = std::to_string(color), l = std::to_string(light);
    source.insert(begin, "Surface surface = SurfaceOf(s" + c + ", input.t[1].xy * g_textureScale[" + std::to_string(color / 2) +
                             (color % 2 ? "].zw" : "].xy") + ", t" + l + ", s" + l + ", input.t[1].zw * g_textureScale[" +
                             std::to_string(light / 2) + (light % 2 ? "].zw" : "].xy") +
                             (plain ? ", input.t[1].xy, input.t[0].xyz, input.t[2].xyz, input.t[5].xyz);\n    r[0].xyz = normalize(r[0].xyz + 1e-6) - (surface.T * surface.slope.x + surface.B * surface.slope.y);\n"
                                    : ", input.t[2].xy, input.t[0].xyz, input.t[5].xyz, input.t[8].xyz);\n") +
                             "    float snow = g_weather.y > 0.0 ? SnowOn(input.position, input.t[0].xyz) : 0.0;\n"
                             // White ground beside a fire would only burn out: the baked light is (2 * map) squared.
                             "    float3 snowColor = float3(0.66, 0.71, 0.79);\n    [branch] if (snow > 0.0) {\n        float baked = 2.0 * t" + l + ".SampleLevel(s" + l +
                             ", input.t[1].zw * g_textureScale[" + std::to_string(light / 2) + (light % 2 ? "].zw" : "].xy") + ", 0).g;\n"
                             "        snowColor /= max(1.0, 0.25 + 0.75 * baked * baked);\n    }\n    float2 wetBump = 0.0;\n    float wetTone = 0.0;\n    ");
    // Snow does not shine: c4 is the strength of the title's highlight.
    for (const char* shine : {"(c[4]).xyzz)", "(c[4]).xxxx)"}) {
        const size_t at = source.find(shine, begin);
        if (at != std::string::npos) source.insert(at + std::strlen(shine) - 1, " * (1.0 - 0.95 * snow)");
    }
    const size_t end = source.find("output.color = oC;");
    if (end == std::string::npos) return {};
    // The air between (r10) dims what the floor mirrors as it does the floor.
    source.insert(end, "if (g_wet.y > 0.0) oC[0].rgb = Wet(oC[0].rgb, surface, wetBump, wetTone, input.position, saturate(input.t[" + std::string(plain ? "7" : "10") + "].xyz), input.t[0].xyz);\n    ");
    const size_t main = source.find("PixelOutput main(");
    const size_t member = source.find("float4 g_lighting;");
    const size_t close = member == std::string::npos ? member : source.find("\n};", member);
    if (close == std::string::npos || main == std::string::npos) return {};
    // A shadow also dims what the wet ground mirrors, or it would fade there; least in the puddles.
    const bool shaded = source.find("g_shadowAmount") != std::string::npos;
    source.insert(main, std::string("#define WET_SHADE ") + (shaded ? "(1.0 - g_shadowAmount * (1.0 - 0.5 * puddle))" : "1.0") + "\n" +
                            kSurface + kWet);
    source.insert(close, "\n    float4 g_pictureFade;\n    float4 g_detail;\n    float4 g_blade[4];\n    float4 g_surface;\n    float4 g_wet;\n    float4 g_wetWorld[3];\n    float4 g_wetPicture[3];\n    float4 g_weather;\n    float4 g_roofAt;");
    return source;
}

namespace {
constexpr const char* kBloodyBlade = R"(
float BladeHash(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }
float BladeNoise(float2 p) {
    float2 cell = floor(p), f = p - cell;
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(BladeHash(cell), BladeHash(cell + float2(1, 0)), f.x),
                lerp(BladeHash(cell + float2(0, 1)), BladeHash(cell + 1.0), f.x), f.y);
}
// How bloody this pixel of the sword is. The blade lies along -z, from the guard at 10.5 to its tip.
float BladeBlood(float4 pixel) {
    float4 at = float4((pixel.x * g_blade[3].z - 1.0) * pixel.w, (1.0 - pixel.y * g_blade[3].w) * pixel.w, pixel.w, 1.0);
    float3 place = float3(dot(g_blade[0], at), dot(g_blade[1], at), dot(g_blade[2], at));
    float along = -place.z - 11.0, run = saturate(along / (g_blade[3].y - 11.0));
    // Long streaks, patches at the edges, and most of it near the tip. The last of it is there too.
    float streaks = 0.55 * BladeNoise(float2(along * 0.11, place.x * 1.3 + 7.0)) +
                    0.45 * BladeNoise(float2(along * 0.45, place.x * 2.1 + place.y * 2.0 + 31.0));
    float amount = g_blade[3].x, blood = streaks + 0.34 * run + 0.95 * amount - 1.40;
    return along > 0.0 ? smoothstep(0.0, 0.30, blood) * saturate(amount * 6.0) : 0.0;
}

)";
}  // namespace

std::string bloodyBlade(const std::string& hlsl) {
    // The color picture and the one of its shine, both read once at the first interpolator.
    static const std::regex read(R"(float2 uv = r\[0\]\.xy;\s+uv \*= [^;]+;\s+float4 texel = t([01])\.Sample\(s[01], uv\);\s+texel = ApplySwizzle\([^;]+\);\n)");
    std::string source;
    auto from = hlsl.begin();
    bool color = false;
    for (std::sregex_iterator i(hlsl.begin(), hlsl.end(), read), end; i != end; ++i) {
        const std::smatch& m = *i;
        source.append(from, m[0].second);
        from = m[0].second;
        // Wet: red where it is thin, darker where it is thick, and it still shines.
        if (m[1].str() == "0") {
            if (color) return {};
            color = true;
            source += "{ float wet = BladeBlood(input.position); texel.rgb = lerp(texel.rgb, lerp(float3(0.34, 0.016, 0.012), float3(0.15, 0.004, 0.004), wet), saturate(wet * 2.2) * 0.94); }\n";
        } else {
            source += "texel.rgb *= 1.0 - 0.6 * BladeBlood(input.position);\n";
        }
    }
    if (!color) return {};
    source.append(from, hlsl.end());
    const size_t main = source.find("PixelOutput main("), member = source.find("float4 g_lighting;");
    const size_t close = member == std::string::npos ? member : source.find("\n};", member);
    if (close == std::string::npos || main == std::string::npos) return {};
    source.insert(main, kBloodyBlade);
    source.insert(close, "\n    float4 g_pictureFade;\n    float4 g_detail;\n    float4 g_blade[4];");
    return source;
}

const std::filesystem::path& directory() {
    static const std::filesystem::path path = [] {
        // Under cache/, which RecompLauncher's save backups leave out (the game's cache: device
        // is the same folder). Earlier releases kept it in shadercache/: only a cache, so
        // it is removed rather than moved.
        auto result = userDataDirectory() / "cache" / "shaders";
        std::error_code error;
        std::filesystem::remove_all(userDataDirectory() / "shadercache", error);
        std::filesystem::create_directories(result, error);
        return result;
    }();
    return path;
}

uint64_t microcodeHash(const std::vector<uint32_t>& words) {
    uint64_t hash = 1469598103934665603ull;
    for (const uint32_t word : words) hash = (hash ^ word) * 1099511628211ull;
    return hash;
}

UINT compileFlags() {
    // TENCHU_SHADER_OPT: optimization level 0-3 (default 1), or -1 to skip optimization.
    static const int optimization = [] {
        char value[8]{};
        return GetEnvironmentVariableA("TENCHU_SHADER_OPT", value, sizeof(value)) ? atoi(value) : 1;
    }();
    // IEEE strictness: translated guest code relies on exact 0 * inf and infinity rules, so
    // the driver must not refactor it with fast math (as Xenia's and Darkness's shaders).
    return D3DCOMPILE_IEEE_STRICTNESS | (optimization < 0    ? D3DCOMPILE_SKIP_OPTIMIZATION
                                         : optimization == 0 ? D3DCOMPILE_OPTIMIZATION_LEVEL0
                                         : optimization == 1 ? D3DCOMPILE_OPTIMIZATION_LEVEL1
                                         : optimization == 2 ? D3DCOMPILE_OPTIMIZATION_LEVEL2
                                                             : D3DCOMPILE_OPTIMIZATION_LEVEL3);
}

std::filesystem::path file(const std::string& hlsl, const char* profile) {
    uint64_t hash = 1469598103934665603ull;
    for (const char c : hlsl) hash = (hash ^ uint8_t(c)) * 1099511628211ull;
    hash = (hash ^ compileFlags()) * 1099511628211ull;
    char name[64];
    snprintf(name, sizeof(name), "%s_%016llX.dxbc", profile, (unsigned long long)hash);
    return directory() / name;
}

ID3DBlob* compile(const std::string& hlsl, const char* profile, ID3DBlob** errors, bool* loaded) {
    const auto path = file(hlsl, profile);
    ID3DBlob* code = nullptr;
    if (std::FILE* cached = _wfopen(path.c_str(), L"rb")) {
        std::fseek(cached, 0, SEEK_END);
        const long size = std::ftell(cached);
        std::fseek(cached, 0, SEEK_SET);
        if (size > 0 && SUCCEEDED(D3DCreateBlob(size_t(size), &code)) &&
            std::fread(code->GetBufferPointer(), 1, size_t(size), cached) != size_t(size)) {
            code->Release();
            code = nullptr;
        }
        std::fclose(cached);
    }
    if (loaded) *loaded = code != nullptr;
    if (!code && SUCCEEDED(D3DCompile(hlsl.data(), hlsl.size(), nullptr, nullptr, nullptr, "main", profile,
                                      compileFlags(), 0, &code, errors)))
        store(path, code);
    return code;
}

Prepared prepare(const std::function<bool(const std::string&, std::vector<uint8_t>&)>& read,
                 const std::function<void(int done, int total)>& progress) {
    struct Job {
        xenos::ShaderType type;
        std::vector<uint32_t> words;
        bool character;  // from the characters' effect: characterDetail too
        bool mesh;       // from the rigid meshes' effect: bloodyBlade too
        std::string own;  // not the title's: our sky and weather, ready to compile
        const char* profile = nullptr;
    };
    std::vector<Job> jobs;
    std::set<uint64_t> known;
    Prepared result;
    for (const char* name : kEffects) {
        std::vector<uint8_t> bytes;
        const std::string path = std::string("DATA/") + name + ".FXO";
        if (!read(path, bytes)) {
            result.problem = path + " could not be read from the disc.";
            return result;
        }
        const auto shaders = readEffect(bytes);
        if (shaders.empty()) {
            result.problem = path + " holds no shaders this version knows.";
            return result;
        }
        const auto add = [&](xenos::ShaderType type, std::vector<uint32_t> words) {
            if (known.insert(microcodeHash(words)).second) jobs.push_back({type, std::move(words), std::string(name) == "K2XSkinMesh", std::string(name) == "K2XMesh"});
        };
        for (const EffectShader& shader : shaders) {
            if (shader.type == xenos::ShaderType::Pixel) add(shader.type, shader.words);
            else
                for (const VertexLayout& layout : vertexLayouts())
                    if (layoutFits(shader, layout)) add(shader.type, bindLayout(shader, layout));
        }
    }
    const auto addOwn = [&](std::string source, const char* profile) {
        Job job{};
        job.own = std::move(source), job.profile = profile;
        jobs.push_back(std::move(job));
    };
    addOwn(NightSky::source(), "ps_5_0");
    int passes = 0;
    const WeatherEffects::Pass* pass = WeatherEffects::passes(passes);
    for (int i = 0; i < passes; ++i) addOwn(WeatherEffects::source(pass[i].entry), pass[i].profile);
    addOwn(RayLight::source("vsFull"), "vs_5_0");
    for (const char* entry : RayLight::kEntries) addOwn(RayLight::source(entry), "ps_5_0");
    addOwn(RoundOutline::hull(), "hs_5_0");
    addOwn(RoundOutline::domain(), "ds_5_0");
    result.total = int(jobs.size());

    std::atomic<size_t> next{0};
    std::atomic<int> compiled{0}, failed{0};
    std::mutex mutex;
    std::condition_variable changed;
    int done = 0;
    const auto work = [&] {
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
        setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 5);
#endif
        for (size_t i; (i = next++) < jobs.size();) {
            const Job& job = jobs[i];
            const char* profile = job.profile ? job.profile : profileOf(job.type);
            const auto build = [&](const std::string& source) {
                ID3DBlob* errors = nullptr;
                bool loaded = false;
                ID3DBlob* code = compile(source, profile, &errors, &loaded);
                // Compiled, or found, and really on the disk.
                std::error_code error;
                if (!code || !std::filesystem::exists(file(source, profile), error)) {
                    ++failed;
                    logf("[shaders] %016llX failed: %s", (unsigned long long)microcodeHash(job.words),
                         errors ? static_cast<const char*>(errors->GetBufferPointer()) : "cannot write the cache");
                } else if (!loaded) {
                    ++compiled;
                }
                if (code) code->Release();
                if (errors) errors->Release();
            };
            if (job.profile) {
                build(job.own);
            } else {
            const auto translated = xenos::translate(xenos::decode(job.type, job.words));
            const std::string& hlsl = translated.hlsl;
            build(hlsl);
            if (microcodeHash(job.words) == kSceneComposite) {
                if (const std::string adjustable = adjustableComposite(hlsl); !adjustable.empty()) build(adjustable);
            } else if (job.type == xenos::ShaderType::Vertex) {
                if (litCharacter(hlsl))
                    if (const std::string round = RoundOutline::vertex(hlsl); !round.empty()) build(round);
            } else if (job.type == xenos::ShaderType::Pixel) {
                if (const std::string smooth = withCoverage(hlsl); !smooth.empty()) build(smooth);
                if (job.character)
                    if (const std::string detail = characterDetail(hlsl, translated.info); !detail.empty()) {
                        build(detail);
                        if (const std::string smooth = withCoverage(detail); !smooth.empty()) build(smooth);
                    }
                const auto buildSurface = [&](const std::string& from) {
                    if (!job.mesh) return;
                    if (const std::string surface = remasteredSurface(from, translated.info); !surface.empty()) {
                        build(surface);
                        if (const std::string smooth = withCoverage(surface); !smooth.empty()) build(smooth);
                    }
                };
                buildSurface(hlsl);
                if (job.mesh)
                    if (const std::string blade = bloodyBlade(hlsl); !blade.empty()) {
                        build(blade);
                        if (const std::string smooth = withCoverage(blade); !smooth.empty()) build(smooth);
                    }
                if (microcodeHash(job.words) == kPictureShader)
                    if (const std::string blended = blendPictures(hlsl); !blended.empty()) build(blended);
                if (const std::string fine = fineShadows(hlsl, translated.info); !fine.empty()) {
                    build(fine);
                    if (const std::string smooth = withCoverage(fine); !smooth.empty()) build(smooth);
                    buildSurface(fine);
                }
            }
            }
            {
                std::lock_guard lock(mutex);
                ++done;
            }
            changed.notify_one();
        }
    };
    std::vector<std::thread> workers;
    const unsigned cores = (std::max)(2u, std::thread::hardware_concurrency());
    for (unsigned i = 0; i + 1 < cores; ++i) workers.emplace_back(work);
    for (int shown = -1; shown < result.total;) {
        {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return done != shown; });
            shown = done;
        }
        progress(shown, result.total);
    }
    for (auto& worker : workers) worker.join();
    result.compiled = compiled;
    result.failed = failed;
    return result;
}

}  // namespace tz::gpu::shader_cache
