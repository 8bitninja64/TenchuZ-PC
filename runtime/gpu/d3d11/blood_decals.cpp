#include "gpu/d3d11/blood_decals.h"

#include "kernel/kernel.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace tz::gpu {
namespace {

constexpr size_t kMaxQuads = 64;

struct Decal {
    float origin[4];     // corner 0, from the batch's own origin
    float side[4];       // to corner 1; w: 1 / length squared
    float up[4];         // to corner 3; w: 1 / length squared
    float normal[4];     // w: how far from the plane a surface may be
    float color[4];
    float uv[4];         // at corner 0, and the way to the opposite corner
    float foot[4];       // BloodDecals::Place::foot
};
struct Constants {
    float toClip[4][4];    // rows
    float fromClip[4][4];  // rows
    float target[4];       // 2 / width, 2 / height
    float picture[2];
    uint32_t swizzle, unused;
    Decal decals[kMaxQuads];
};

const char* kShader = R"(
struct Decal { float4 origin, side, up, normal, color, uv, foot; };
cbuffer Blood : register(b0) {
    float4 toClip[4], fromClip[4];
    float4 target;
    float2 pictureScale; uint swizzle, unused;
    Decal decals[64];
};
#ifdef MULTISAMPLED
Texture2DMS<float> depths : register(t0);
float Depth(int2 at) { return depths.Load(at, 0); }
#else
Texture2D<float> depths : register(t0);
float Depth(int2 at) { return depths.Load(int3(at, 0)); }
#endif
Texture2D<float4> picture : register(t1);
SamplerState linearClamp : register(s0);

struct Varying { float4 position : SV_Position; nointerpolation uint decal : DECAL; };

Varying vs(uint id : SV_VertexID) {
    // A box, its faces' corners counterclockwise from outside.
    static const float2 kSquare[6] = {float2(0, 0), float2(1, 0), float2(1, 1), float2(0, 0), float2(1, 1), float2(0, 1)};
    uint corner = id % 36, face = corner / 6, axis = face % 3;
    bool outer = face >= 3;
    float2 square = kSquare[corner % 6];
    if (!outer) square = square.yx;
    float3 at = axis == 0 ? float3(outer, square) : axis == 1 ? float3(square.y, outer, square.x) : float3(square, outer);
    Varying output;
    output.decal = id / 36;
    Decal d = decals[output.decal];
    float4 world = float4(d.origin.xyz + d.side.xyz * at.x + d.up.xyz * at.y + d.normal.xyz * d.normal.w * (at.z * 2.0 - 1.0), 1.0);
    output.position = float4(dot(toClip[0], world), dot(toClip[1], world), dot(toClip[2], world), dot(toClip[3], world));
    return output;
}

float3 Place(int2 at) {  // the point of the scene seen in a pixel
    float4 clip = float4((float2(at) + 0.5) * target.xy * float2(1, -1) + float2(-1, 1), Depth(at), 1.0);
    float4 world = float4(dot(fromClip[0], clip), dot(fromClip[1], clip), dot(fromClip[2], clip), dot(fromClip[3], clip));
    return world.xyz / world.w;
}
float3 Shorter(float3 a, float3 b) { return dot(a, a) < dot(b, b) ? a : b; }

float Hash(float2 p) { return frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453); }
float Noise(float2 p) {
    float2 cell = floor(p), f = p - cell;
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(Hash(cell), Hash(cell + float2(1, 0)), f.x), lerp(Hash(cell + float2(0, 1)), Hash(cell + 1.0), f.x), f.y);
}
// The sole of a split-toed tabi, 26 units long. x: to the outer side of the foot, y: to the toes.
float Sole(float2 p, float soft) {
    static const float4 kParts[5] = {float4(0.0, -8.4, 4.1, 4.6), float4(0.9, -2.0, 3.4, 6.8), float4(0.2, 4.0, 5.3, 4.8),
                                     float4(-2.8, 10.0, 2.2, 3.1), float4(2.0, 9.3, 3.0, 2.9)};
    float covered = 0.0;
    [unroll] for (int i = 0; i < 5; ++i) {
        float reach = length((p - kParts[i].xy) / kParts[i].zw);
        covered = max(covered, 1.0 - smoothstep(0.85 - soft, 1.1 + soft, reach));
    }
    return covered;
}

float4 ps(Varying input) : SV_Target {
    Decal d = decals[input.decal];
    int2 pixel = int2(input.position.xy);
    float3 place = Place(pixel), from = place - d.origin.xyz;
    float2 st = float2(dot(from, d.side.xyz) * d.side.w, dot(from, d.up.xyz) * d.up.w);
    // On the ground less far up than down: blood lies under a body or a foot, not on it.
    float above = dot(from, d.normal.xyz) * (d.normal.y < 0.0 ? -1.0 : 1.0);
    float off = abs(above) / (abs(d.normal.y) > 0.7 && above > 0.0 ? min(d.normal.w, 9.0) : d.normal.w);
    if (any(st < 0.0) || any(st > 1.0) || off > 1.0) discard;
    // The surface's direction, from the neighbours that belong to the same surface.
    float3 across = Shorter(Place(pixel + int2(1, 0)) - place, place - Place(pixel - int2(1, 0)));
    float3 down = Shorter(Place(pixel + int2(0, 1)) - place, place - Place(pixel - int2(0, 1)));
    float3 facing = cross(across, down);
    float towards = abs(dot(facing, d.normal.xyz)) / max(length(facing), 1e-9);
    float shown = smoothstep(0.45, 0.65, towards) * (1.0 - smoothstep(0.7, 1.0, off));
    if (shown <= 0.0) discard;
    if (d.foot.z != 0.0) {
        float2 at = (from - 0.5 * (d.side.xyz + d.up.xyz)).xz, toes = d.foot.xy;
        float2 sole = float2(dot(at, float2(toes.y, -toes.x)) * d.foot.z, dot(at, toes));
        float print = Sole(sole, min(max(length(across), length(down)) * 0.15, 0.6));
        // Patchy, and more so with little blood left. Every print has patches of its own.
        float patches = 0.65 * Noise(sole * 0.55 + d.foot.w) + 0.35 * Noise(sole * 1.7 + d.foot.w);
        print *= smoothstep(-0.05, 0.3, patches - lerp(0.42, 0.12, saturate(d.color.a)));
        if (print <= 0.0) discard;
        return float4(d.color.rgb, d.color.a * print * shown);
    }
    float width, height;
    picture.GetDimensions(width, height);
    float2 texels = abs(d.uv.zw) * pictureScale * float2(width, height);
    float density = max(texels.x * sqrt(d.side.w), texels.y * sqrt(d.up.w));
    float level = clamp(0.5 * log2(max(length(across) * length(down), 1e-9)) + log2(density), 0.0, 3.0);
    // Stay inside this picture of the sheet.
    float2 margin = min(0.5 * exp2(ceil(level)) / texels, 0.5);
    float2 uv = (d.uv.xy + d.uv.zw * clamp(st, margin, 1.0 - margin)) * pictureScale;
    float4 texel = picture.SampleLevel(linearClamp, uv, level), color;
    [unroll] for (uint i = 0; i < 4; ++i) {
        uint select = (swizzle >> (i * 3)) & 7;
        color[i] = select < 4 ? texel[select] : (select == 5 ? 1.0 : 0.0);
    }
    color *= d.color;
    color.a *= shown;
    return color;
}
)";

// Drops in the air: a thin square from where a drop was a moment ago to where it is, facing the camera.
struct Drop {
    float head[4], tail[4];  // from the batch's own origin; head.w: half the width
};
struct DropConstants {
    float toClip[4][4];  // rows
    float target[4];     // width, height
    Drop drops[kMaxQuads];
};
constexpr float kShutter = 0.009f;  // seconds a streak is long

const char* kDropShader = R"(
struct Drop { float4 head, tail; };
cbuffer Drops : register(b0) { float4 toClip[4]; float4 target; Drop drops[64]; };
#ifdef MULTISAMPLED
Texture2DMS<float> depths : register(t0);
float Depth(int2 at) { return depths.Load(at, 0); }
#else
Texture2D<float> depths : register(t0);
float Depth(int2 at) { return depths.Load(int3(at, 0)); }
#endif
struct Varying { float4 position : SV_Position; noperspective float3 place : PLACE; };
float4 Clip(float3 p) { float4 at = float4(p, 1.0); return float4(dot(toClip[0], at), dot(toClip[1], at), dot(toClip[2], at), dot(toClip[3], at)); }
Varying vs(uint id : SV_VertexID) {
    static const float2 kSquare[6] = {float2(0, -1), float2(1, -1), float2(1, 1), float2(0, -1), float2(1, 1), float2(0, 1)};
    Drop d = drops[id / 6];
    float2 corner = kSquare[id % 6];
    float4 head = Clip(d.head.xyz), tail = Clip(d.tail.xyz);
    Varying output;
    if (head.w < 1.0 || tail.w < 1.0) { output.position = float4(0, 0, 0, 0); output.place = 0; return output; }
    float2 from = tail.xy / tail.w * target.xy * 0.5, to = head.xy / head.w * target.xy * 0.5, along = to - from;
    float reach = length(along);
    along = reach > 0.01 ? along / reach : float2(0, 1);
    // Half the width in pixels: how far a unit beside the drop is on the screen. Never thinner than a line.
    float unit = length(float3(toClip[1].xyz)) * target.y * 0.5 / head.w;
    float wide = max(d.head.w * unit, 0.9), shown = min(d.head.w * unit / 0.9, 1.0);
    float2 at = lerp(from - along * wide, to + along * wide, corner.x) + float2(-along.y, along.x) * corner.y * wide;
    float4 end = lerp(tail, head, corner.x);
    output.position = float4(at / (target.xy * 0.5) * end.w, end.z, end.w);
    output.place = float3(corner, 0.35 + 0.65 * shown);
    return output;
}
float4 ps(Varying input) : SV_Target {
    if (input.position.z < Depth(int2(input.position.xy))) discard;  // reversed: nearer is greater
    // Thick at the head, thin behind.
    float side = abs(input.place.y), thick = lerp(0.15, 1.0, saturate(input.place.x));
    float shape = saturate((thick - side) * 2.0) * saturate(input.place.x * 2.5) * saturate((1.0 - input.place.x) * 8.0);
    return float4(0.27, 0.010, 0.010, shape * input.place.z * 0.95);
}
)";

std::mutex g_mutex;
// This frame's list and the ones before: drawing is some frames behind, and drops move.
std::vector<BloodDecals::Place> g_places[4];
size_t g_newest = 0;

void subtract(const float (&a)[3], const float (&b)[3], float* out) {
    for (int i = 0; i < 3; ++i) out[i] = a[i] - b[i];
}
float lengthSquared(const float* v) { return v[0] * v[0] + v[1] * v[1] + v[2] * v[2]; }

bool invert(const double (&m)[4][4], float (&out)[4][4]) {
    double a[4][8]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) a[r][c] = m[r][c];
        a[r][4 + r] = 1.0;
    }
    for (int c = 0; c < 4; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::fabs(a[r][c]) > std::fabs(a[pivot][c])) pivot = r;
        if (std::fabs(a[pivot][c]) < 1e-12) return false;
        std::swap(a[c], a[pivot]);
        const double scale = 1.0 / a[c][c];
        for (double& v : a[c]) v *= scale;
        for (int r = 0; r < 4; ++r) {
            if (r == c) continue;
            const double factor = a[r][c];
            for (int k = 0; k < 8; ++k) a[r][k] -= factor * a[c][k];
        }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) out[r][c] = float(a[r][4 + c]);
    return true;
}

}  // namespace

void BloodDecals::publish(std::vector<Place> places) {
    std::lock_guard lock(g_mutex);
    g_places[g_newest = (g_newest + 1) % std::size(g_places)].swap(places);
}

bool BloodDecals::published(Quad& quad) {
    float(&center)[3] = quad.center;
    for (int i = 0; i < 3; ++i) center[i] = (quad.corner[0][i] + quad.corner[2][i]) * 0.5f;
    const Place* best = nullptr;
    float nearest = 1.0f;
    std::lock_guard lock(g_mutex);
    for (size_t back = 0; back < std::size(g_places); ++back)
        for (const Place& p : g_places[(g_newest + std::size(g_places) - back) % std::size(g_places)]) {
            const float off = (std::max)({std::fabs(p.center[0] - center[0]), std::fabs(p.center[1] - center[1]),
                                          std::fabs(p.center[2] - center[2])});
            if (off < nearest) nearest = off, best = &p;
        }
    if (!best) return false;
    std::memcpy(quad.foot, best->foot, sizeof(quad.foot));
    std::memcpy(quad.speed, best->speed, sizeof(quad.speed));
    quad.drop = best->drop;
    return true;
}

void BloodDecals::initialize(ID3D11Device* device, ID3D11DeviceContext* context) {
    context_ = context;
    const char* source = kShader;
    auto compile = [&](const char* entry, const char* profile, const D3D_SHADER_MACRO* macros) -> ID3DBlob* {
        ID3DBlob *code = nullptr, *errors = nullptr;
        if (FAILED(D3DCompile(source, std::strlen(source), "blood", macros, nullptr, entry, profile, 0, 0, &code, &errors)))
            logf("[d3d11] blood shader %s: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        if (errors) errors->Release();
        return code;
    };
    if (ID3DBlob* code = compile("vs", "vs_5_0", nullptr)) {
        device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex_);
        code->Release();
    }
    const D3D_SHADER_MACRO multisampled[] = {{"MULTISAMPLED", "1"}, {nullptr, nullptr}};
    for (int i = 0; i < 2; ++i)
        if (ID3DBlob* code = compile("ps", "ps_5_0", i ? multisampled : nullptr)) {
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel_[i]);
            code->Release();
        }
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = (sizeof(Constants) + 15) & ~15u;
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    device->CreateBuffer(&buffer, nullptr, &constants_);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    device->CreateSamplerState(&sampler, &sampler_);
    for (int i = 0; i < 2; ++i) {
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = i ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
        raster.ScissorEnable = TRUE;
        raster.MultisampleEnable = TRUE;
        device->CreateRasterizerState(&raster, &raster_[i]);
    }

    source = kDropShader;
    if (ID3DBlob* code = compile("vs", "vs_5_0", nullptr)) {
        device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &dropVertex_);
        code->Release();
    }
    for (int i = 0; i < 2; ++i)
        if (ID3DBlob* code = compile("ps", "ps_5_0", i ? multisampled : nullptr)) {
            device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &dropPixel_[i]);
            code->Release();
        }
    buffer.ByteWidth = (sizeof(DropConstants) + 15) & ~15u;
    device->CreateBuffer(&buffer, nullptr, &dropConstants_);
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].RenderTargetWriteMask = 7;  // the picture's alpha is the title's
    device->CreateBlendState(&blend, &dropBlend_);
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.ScissorEnable = raster.MultisampleEnable = TRUE;
    device->CreateRasterizerState(&raster, &dropRaster_);
    flyingBlood = dropVertex_ && dropPixel_[0] && dropPixel_[1] && dropConstants_ && dropBlend_ && dropRaster_ &&
                  ready(false) && ready(true);
}

void BloodDecals::drawDrops(const std::vector<Quad>& quads, const float (&toClip)[4][4], float width, float height,
                            ID3D11ShaderResourceView* depth, bool multisampled) {
    if (quads.empty() || !depth || !flyingBlood) return;
    DropConstants c;
    const float(&base)[3] = quads[0].center;
    for (int r = 0; r < 4; ++r) {
        double at = toClip[r][3];
        for (int k = 0; k < 3; ++k) at += double(toClip[r][k]) * base[k], c.toClip[r][k] = toClip[r][k];
        c.toClip[r][3] = float(at);
    }
    c.target[0] = width, c.target[1] = height, c.target[2] = c.target[3] = 0.0f;
    uint32_t used = 0;
    for (const Quad& q : quads) {
        if (used == kMaxQuads) break;
        Drop& d = c.drops[used++];
        subtract(q.center, base, d.head);
        for (int i = 0; i < 3; ++i) d.tail[i] = d.head[i] - q.speed[i] * kShutter;
        d.head[3] = q.drop, d.tail[3] = 0.0f;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(dropConstants_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
    std::memcpy(mapped.pData, &c, offsetof(DropConstants, drops) + used * sizeof(Drop));
    context_->Unmap(dropConstants_, 0);
    context_->RSSetState(dropRaster_);
    context_->OMSetBlendState(dropBlend_, nullptr, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(dropVertex_, nullptr, 0);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->PSSetShader(dropPixel_[multisampled], nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &dropConstants_);
    context_->PSSetShaderResources(0, 1, &depth);
    context_->Draw(used * 6, 0);
    ID3D11ShaderResourceView* none = nullptr;
    context_->PSSetShaderResources(0, 1, &none);
}

bool BloodDecals::ready(bool multisampled) const {
    return vertex_ && pixel_[multisampled] && constants_ && sampler_ && raster_[0] && raster_[1];
}

bool BloodDecals::draw(const std::vector<Quad>& quads, const float (&toClip)[4][4], float width, float height,
                       ID3D11ShaderResourceView* depth, bool multisampled, ID3D11ShaderResourceView* picture,
                       const float (&pictureScale)[2], uint32_t swizzle) {
    if (quads.empty() || !depth || !picture || !ready(multisampled)) return false;
    static Constants c;
    // Places are counted from the first square: float32 is too coarse for the inverse otherwise.
    const float(&base)[3] = quads[0].corner[0];
    double matrix[4][4];
    for (int r = 0; r < 4; ++r) {
        for (int k = 0; k < 4; ++k) matrix[r][k] = toClip[r][k];
        for (int k = 0; k < 3; ++k) matrix[r][3] += double(toClip[r][k]) * base[k];
        for (int k = 0; k < 4; ++k) c.toClip[r][k] = float(matrix[r][k]);
    }
    if (!invert(matrix, c.fromClip)) return false;
    c.target[0] = 2.0f / width, c.target[1] = 2.0f / height;
    c.picture[0] = pictureScale[0], c.picture[1] = pictureScale[1];
    c.swizzle = swizzle;
    uint32_t used = 0;
    for (const Quad& q : quads) {
        if (used == kMaxQuads) break;
        Decal& d = c.decals[used];
        subtract(q.corner[0], base, d.origin);
        subtract(q.corner[1], q.corner[0], d.side);
        subtract(q.corner[3], q.corner[0], d.up);
        const float side = lengthSquared(d.side), up = lengthSquared(d.up);
        if (!(side > 0.01f) || !(up > 0.01f)) continue;
        d.side[3] = 1.0f / side, d.up[3] = 1.0f / up;
        d.normal[0] = d.side[1] * d.up[2] - d.side[2] * d.up[1];
        d.normal[1] = d.side[2] * d.up[0] - d.side[0] * d.up[2];
        d.normal[2] = d.side[0] * d.up[1] - d.side[1] * d.up[0];
        const float length = std::sqrt(lengthSquared(d.normal));
        if (!(length > 0.0f)) continue;
        for (int i = 0; i < 3; ++i) d.normal[i] /= length;
        // A big pool lies on more uneven ground than a small splat.
        d.normal[3] = std::clamp(0.2f * std::sqrt((std::max)(side, up)), 14.0f, 28.0f);
        std::memcpy(d.color, q.color, sizeof(d.color));
        d.uv[0] = q.uv[0][0], d.uv[1] = q.uv[0][1];
        d.uv[2] = q.uv[2][0] - q.uv[0][0], d.uv[3] = q.uv[2][1] - q.uv[0][1];
        std::memcpy(d.foot, q.foot, sizeof(q.foot));
        d.foot[3] = std::fmod(std::fabs(q.corner[0][0] * 0.37f + q.corner[0][2] * 0.71f), 97.0f);
        ++used;
    }
    if (!used) return true;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constants_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    std::memcpy(mapped.pData, &c, offsetof(Constants, decals) + used * sizeof(Decal));
    context_->Unmap(constants_, 0);

    // Only the box's far faces are drawn, so it also works with the camera inside it. Which winding
    // those have depends on the handedness of the view.
    const auto& m = matrix;
    const double handed = m[0][0] * (m[1][1] * m[3][2] - m[1][2] * m[3][1]) - m[0][1] * (m[1][0] * m[3][2] - m[1][2] * m[3][0]) +
                          m[0][2] * (m[1][0] * m[3][1] - m[1][1] * m[3][0]);
    context_->RSSetState(raster_[handed > 0.0]);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->VSSetShader(vertex_, nullptr, 0);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->PSSetShader(pixel_[multisampled], nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &constants_);
    context_->PSSetConstantBuffers(0, 1, &constants_);
    ID3D11ShaderResourceView* views[2] = {depth, picture};
    context_->PSSetShaderResources(0, 2, views);
    context_->PSSetSamplers(0, 1, &sampler_);
    context_->Draw(used * 36, 0);
    ID3D11ShaderResourceView* none[2]{};
    context_->PSSetShaderResources(0, 2, none);
    return true;
}

}  // namespace tz::gpu
