#include "gpu/d3d11/weather_effects.h"

#include "gpu/d3d11/post_effects.h"
#include "gpu/d3d11/shader_cache.h"
#include "gpu/stage_models.h"
#include "host/settings.h"
#include "host/weather.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>

namespace tz {
void logf(const char* format, ...);
}

namespace tz::gpu {
namespace {

struct Constants {
    float right[4], up[4], ahead[4];  // the world's axes as the camera sees them
    float origin[4];                  // and the world's origin
    float lens[4];                    // projection: x, y; depth: a, b
    float depth[4];                   // its scale and offset; 2 / the picture's size
    float eye[4];                     // in the world; seconds
    float fall[4];                    // how far all has fallen and drifted (x, y, z); what falls
    float way[4];                     // its velocity; how much of it there is
    float look[4];                    // the lightning: brightness, x, z; does the sky need it too
    float air[4];                     // the color far away, linear; red and blue swapped
    float roof[4];                    // corner x, z, squares a unit; is there a roof map
    float box[4];                     // the box the drops fall in
};

const char* kWeather = R"(
cbuffer Weather : register(b0) {
    float4 g_right, g_up, g_ahead, g_origin;
    float4 g_lens, g_depth;
    float4 g_eye, g_fall, g_way, g_look, g_air, g_roofAt, g_box;
};
Texture2D g_scene : register(t0);
Texture2D<float2> g_depths : register(t1);
Texture2D<float> g_roofs : register(t2);
Texture2D g_small : register(t3);
SamplerState g_clamp : register(s0);

float3 ToView(float3 p) { return g_right.xyz * p.x + g_up.xyz * p.y + g_ahead.xyz * p.z + g_origin.xyz; }
float3 ToWorld(float3 v) { return float3(dot(g_right.xyz, v), dot(g_up.xyz, v), dot(g_ahead.xyz, v)); }
float Distance(int2 at) {
    float z = (g_depths.Load(int3(at, 0)).y - g_depth.y) / g_depth.x;
    return z >= 1.0 ? 1e6 : g_lens.w / (z - g_lens.z);
}
float RoofOver(float2 at) {  // the highest place there
    float2 p = (at - g_roofAt.xy) * g_roofAt.z;
    float2 size;
    g_roofs.GetDimensions(size.x, size.y);
    return g_roofAt.w > 0.0 && all(p >= 0.0) && all(p < size) ? g_roofs.Load(int3(p, 0)) : -1e6;
}
float Open(float3 p) { return p.y > RoofOver(p.xz) - 15.0 ? 1.0 : 0.0; }
float OpenAround(float3 p, float reach) {
    return 0.25 * (Open(p + float3(reach, 0, 0)) + Open(p - float3(reach, 0, 0)) + Open(p + float3(0, 0, reach)) + Open(p - float3(0, 0, reach)));
}
float3 Linear(float3 c) { c = pow(saturate(c), 2.2); return g_air.w > 0.5 ? c.bgr : c; }
float3 Shown(float3 c) { c = pow(saturate(c), 1.0 / 2.2); return g_air.w > 0.5 ? c.bgr : c; }
// The light in the open: the stage's air, and as bright as the scene is.
float3 Ambient() {
    float3 mean = g_small.SampleLevel(g_clamp, 0.5, 6.0).rgb;
    return max(g_air.rgb, mean * float3(0.95, 1.0, 1.1));
}
static const float3 kFlash = float3(0.80, 0.90, 1.10);
float3 Hash3(float n) { return frac(sin(float3(n, n + 17.3, n + 41.7) * float3(12.9898, 78.233, 37.719)) * float3(43758.5453, 22578.1459, 19642.3490)); }
float3 HashCell(float2 p) {
    float3 q = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    q += dot(q, q.yxz + 33.33);
    return frac((q.xxy + q.yzz) * q.zyx);
}

// ---- The whole picture ----
struct Full { float4 position : SV_Position; };
Full vsFull(uint id : SV_VertexID) {
    Full o;
    o.position = float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0);
    return o;
}
// The mean of 4 x 4 places of each part: small bright lanterns must not make it blink.
float4 psSmall(Full i) : SV_Target {
    float3 sum = 0.0;
    [unroll] for (int y = 0; y < 4; ++y)
        [unroll] for (int x = 0; x < 4; ++x)
            sum += min(Linear(g_scene.SampleLevel(g_clamp, (i.position.xy - 0.5 + (float2(x, y) + 0.5) / 4.0) / float2(64.0, 32.0), 0).rgb), 0.5);
    return float4(sum / 16.0, 1.0);
}
// Small crowns where drops hit level ground.
float Splashes(float2 at, float seconds, float amount, float pixel) {
    float light = 0.0;
    [unroll] for (int layer = 0; layer < 2; ++layer) {
        float size = layer == 0 ? 15.0 : 23.0;
        float2 p = at / size + float(layer) * 7.37, cell = floor(p);
        float3 own = HashCell(cell);
        float turn = seconds * (1.9 + own.z) + own.x * 7.0, age = frac(turn);
        float3 now = HashCell(cell + floor(turn) * 0.731 + 3.1);
        if (now.z > amount) continue;
        float2 from = (p - cell - 0.3 - 0.4 * now.xy) * size;
        float radius = 0.6 + 5.2 * sqrt(age), away = abs(length(from) - radius), wide = max(0.55, pixel * 0.7);
        light += saturate(1.0 - away / wide) * (1.0 - age) * (1.0 - age) * min(1.0, 0.55 / wide);
        light += saturate(1.0 - length(from) / max(1.1, pixel)) * saturate(1.0 - age * 6.0) * min(1.0, 1.1 / pixel);
    }
    return light;
}
float4 psAir(Full i) : SV_Target {
    int2 pixel = int2(i.position.xy);
    float4 scene = g_scene.Load(int3(pixel, 0));
    float3 light = Linear(scene.rgb);
    float z = Distance(pixel);
    float2 ndc = float2(i.position.x * g_depth.z - 1.0, 1.0 - i.position.y * g_depth.w);
    float3 ray = float3(ndc / g_lens.xy, 1.0), way = ToWorld(ray);
    bool sky = z > 9e5;
    float3 ambient = Ambient();
    float flash = g_look.x, kind = g_fall.w, amount = g_way.w;
    if (!sky) {
        float3 P = g_eye.xyz + way * z;
        // The surface's direction from its nearer neighbors.
        float l = Distance(pixel - int2(1, 0)), r = Distance(pixel + int2(1, 0)), t = Distance(pixel - int2(0, 1)), b = Distance(pixel + int2(0, 1));
        float2 step = g_depth.zw / g_lens.xy;
        float3 X = abs(r - z) < abs(z - l) ? ToWorld((ray + float3(step.x, 0, 0)) * r) - way * z : way * z - ToWorld((ray - float3(step.x, 0, 0)) * l);
        float3 Y = abs(b - z) < abs(z - t) ? ToWorld((ray - float3(0, step.y, 0)) * b) - way * z : way * z - ToWorld((ray + float3(0, step.y, 0)) * t);
        float3 N = normalize(cross(X, Y) + 1e-9);
        if (dot(N, way) > 0.0) N = -N;
        [branch] if (flash > 0.003) {
            // The lightning lights what the sky lights. What a surface is like shows in what it looks like now.
            float open = OpenAround(P + N * 20.0, 35.0), from = saturate(dot(N, normalize(float3(g_look.y, 0.75, g_look.z))));
            float3 albedo = light / (ambient * 1.6 + dot(light, 0.333) * 0.55 + 0.004);
            light += albedo * kFlash * flash * (0.08 + 0.30 * from) * lerp(0.10, 1.0, open);
        }
        [branch] if (kind != 2.0 && amount > 0.0 && N.y > 0.75 && z < 2200.0) {
            float s = Splashes(P.xz, g_eye.w, 0.20 + 0.65 * amount, z * step.y) * Open(P + float3(0, 6, 0));
            light += s * (ambient * 1.6 + 0.012 + kFlash * flash * 0.15) * (1.0 - smoothstep(1300.0, 2200.0, z));
        }
    } else if (g_look.w > 0.0) {
        light += kFlash * flash * 0.10;
    }
    // The veil: only where it falls, so from inside a room only what is outside grows pale.
    float through = min(z, 12000.0), outside = 0.0;
    float length1 = length(ray);
    [unroll] for (int k = 0; k < 6; ++k) outside += Open(g_eye.xyz + way * through * (float(k) + 0.5) / 6.0);
    float thick = kind == 2.0 ? 1.0 / 6500.0 : 1.0 / 8500.0;
    float veil = (1.0 - exp(-through * length1 * outside / 6.0 * thick * amount)) * (kind == 2.0 ? 0.75 : 0.62);
    light = lerp(light, ambient * (kind == 2.0 ? 1.25 : 0.95) + kFlash * flash * 0.07, veil);
    // Far darkness shows steps: a little noise hides them.
    float grain = frac(52.9829189 * frac(dot(i.position.xy, float2(0.06711056, 0.00583715)))) - 0.5;
    return float4(Shown(light) + grain / 255.0, scene.a);
}

// ---- Drops and flakes ----
struct Drop { float4 position : SV_Position; noperspective float2 place : PLACE; nointerpolation float4 light : LIGHT; float away : AWAY; };
Drop vsDrops(uint id : SV_VertexID) {
    static const float2 kSquare[6] = {float2(0, -1), float2(1, -1), float2(1, 1), float2(0, -1), float2(1, 1), float2(0, 1)};
    Drop o;
    o.position = float4(0, 0, 0, 0), o.place = 0.0, o.light = 0.0, o.away = 0.0;
    uint number = id / 6;
    float2 corner = kSquare[id % 6];
    float3 own = Hash3(float(number) * 0.7548777 + 1.0), more = Hash3(float(number) * 0.5698403 + 91.0);
    bool snow = g_fall.w == 2.0;
    // Each falls at a speed of its own: whole 64ths, so that all come round together.
    float pace = (54.0 + floor(more.x * 20.0)) / 64.0;
    float3 moved = float3(g_fall.x, -g_fall.y * pace, g_fall.z);
    // The box lies mostly ahead of the camera.
    float3 look = ToWorld(float3(0, 0, 1)), center = g_eye.xyz + float3(look.x, look.y * 0.5, look.z) * 700.0;
    float3 p = (frac(own + (moved - center) / g_box.xyz) - 0.5) * g_box.xyz + center;
    if (snow) {
        float2 swing = g_eye.w * (0.6 + 0.9 * more.yz) + own.xz * 40.0;
        p.xz += float2(sin(swing.x), cos(swing.y)) * (9.0 + 14.0 * more.x);
    }
    float3 v = ToView(p);
    if (v.z < 25.0) return o;
    if (p.y < RoofOver(p.xz)) return o;  // under a roof, or in the ground
    float3 velocity = float3(g_way.x, -g_way.y * pace, g_way.z);
    float unit = g_lens.y / (g_depth.w * v.z);  // pixels a unit
    float2 half2 = 1.0 / g_depth.zw, middle = v.xy * g_lens.xy / v.z * half2, at;
    float shown;
    if (snow) {
        float radius = (0.55 + 0.75 * more.y * more.y) * unit, drawn = max(radius, 1.0);
        shown = (radius / drawn) * (radius / drawn) * 0.85;
        drawn = min(drawn, 0.02 * half2.y);
        at = middle + float2(corner.x * 2.0 - 1.0, corner.y) * drawn * 1.3;
    } else {
        // What the eye (or a camera at 1/45 s) sees of a drop: a line.
        float3 w = ToView(p - velocity / 45.0);
        if (w.z < 25.0) return o;
        float2 tail = w.xy * g_lens.xy / w.z * half2, along = middle - tail;
        float reach = max(length(along), 1e-3), wide = 0.20 * unit, drawn = clamp(wide, 0.75, 2.4);
        along /= reach;
        shown = sqrt(min(wide / drawn, 1.0)) * 0.50;
        at = lerp(tail, middle, corner.x) + float2(-along.y, along.x) * corner.y * drawn;
    }
    // Gone at the box's rim and right before the camera.
    float away = v.z;
    shown *= smoothstep(25.0, 110.0, away) * (1.0 - smoothstep(1100.0, 1600.0, away));
    if (shown < 0.004) return o;
    float3 ambient = Ambient();
    o.light = float4(Shown(snow ? ambient * 3.2 + 0.030 + kFlash * g_look.x * 0.45 : ambient * 5.5 + 0.050 + kFlash * g_look.x * 0.60), shown);
    o.position = float4(at / half2 * v.z, 0.5 * v.z, v.z);
    o.place = corner;
    o.away = away;
    return o;
}
float4 psRain(Drop i) : SV_Target {
    float front = saturate((Distance(int2(i.position.xy)) - i.away) / 12.0);
    float shape = (1.0 - abs(i.place.y)) * smoothstep(0.0, 0.5, i.place.x) * (1.0 - smoothstep(0.85, 1.0, i.place.x));
    return float4(i.light.rgb, i.light.a * shape * front);
}
float4 psSnow(Drop i) : SV_Target {
    float front = saturate((Distance(int2(i.position.xy)) - i.away) / 12.0);
    float r = length(float2(i.place.x * 2.0 - 1.0, i.place.y));
    return float4(i.light.rgb, i.light.a * (1.0 - smoothstep(0.35, 1.0, r)) * front);
}
)";

const WeatherEffects::Pass kPasses[] = {{"vsFull", "vs_5_0"}, {"psSmall", "ps_5_0"}, {"psAir", "ps_5_0"},
                                        {"vsDrops", "vs_5_0"}, {"psRain", "ps_5_0"}, {"psSnow", "ps_5_0"}};

template <typename T> void release(T*& object) {
    if (object) object->Release();
    object = nullptr;
}

}  // namespace

std::string WeatherEffects::source(const char* entry) { return std::string("#define ") + entry + " main\n" + kWeather; }
const WeatherEffects::Pass* WeatherEffects::passes(int& count) {
    count = int(std::size(kPasses));
    return kPasses;
}

struct WeatherEffects::Shaders {
    ID3D11VertexShader *full = nullptr, *drops = nullptr;
    ID3D11PixelShader *small_ = nullptr, *air = nullptr, *rain = nullptr, *snow = nullptr;
    std::atomic<bool> made{false};
};

bool WeatherEffects::ready(ID3D11Device* device, ID3D11DeviceContext* context) {
    if (!shaders_) {
        device_ = device, context_ = context;
        shaders_ = new Shaders;  // kept until the program ends: the thread below writes into it
        D3D11_BUFFER_DESC buffer{sizeof(Constants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        device->CreateBuffer(&buffer, nullptr, &constants_);
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&sampler, &clamp_);
        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0].BlendEnable = TRUE;
        blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        blend.RenderTarget[0].BlendOp = blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
        blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
        blend.RenderTarget[0].RenderTargetWriteMask = 7;  // the picture's alpha is the title's
        device->CreateBlendState(&blend, &blend_);
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        device->CreateRasterizerState(&raster, &raster_);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 64, desc.Height = 32, desc.ArraySize = 1, desc.MipLevels = 0;
        desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &small_))) {
            device->CreateRenderTargetView(small_, nullptr, &smallTarget_);
            device->CreateShaderResourceView(small_, nullptr, &smallView_);
        }
        std::thread([device, shaders = shaders_] {
            bool all = true;
            const auto compiled = [&](const char* entry, const char* profile, auto create) {
                ID3DBlob* errors = nullptr;
                if (ID3DBlob* code = shader_cache::compile(source(entry), profile, &errors)) {
                    create(code->GetBufferPointer(), code->GetBufferSize());
                    code->Release();
                } else {
                    all = false;
                    logf("[weather] %s did not compile: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                }
                if (errors) errors->Release();
            };
            const auto pixel = [&](const char* entry, ID3D11PixelShader*& shader) {
                compiled(entry, "ps_5_0", [&](const void* code, size_t size) { device->CreatePixelShader(code, size, nullptr, &shader); });
            };
            const auto vertex = [&](const char* entry, ID3D11VertexShader*& shader) {
                compiled(entry, "vs_5_0", [&](const void* code, size_t size) { device->CreateVertexShader(code, size, nullptr, &shader); });
            };
            vertex("vsFull", shaders->full), vertex("vsDrops", shaders->drops);
            pixel("psSmall", shaders->small_), pixel("psAir", shaders->air), pixel("psRain", shaders->rain), pixel("psSnow", shaders->snow);
            shaders->made = all;
        }).detach();
    }
    return shaders_->made && constants_ && clamp_ && blend_ && raster_ && smallTarget_ && smallView_;
}

bool WeatherEffects::ensureTargets(UINT width, UINT height) {
    if (pictureView_ && width_ == width && height_ == height) return true;
    release(pictureView_), release(pictureTarget_), release(picture_);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width, desc.Height = height, desc.ArraySize = desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &picture_))) return false;
    device_->CreateRenderTargetView(picture_, nullptr, &pictureTarget_);
    device_->CreateShaderResourceView(picture_, nullptr, &pictureView_);
    width_ = width, height_ = height;
    if (pictureTarget_ && pictureView_) return true;
    release(pictureView_), release(pictureTarget_), release(picture_);
    return false;
}

ID3D11ShaderResourceView* WeatherEffects::roofs(float (&where)[4]) {
    const auto shape = stageShape();
    if (!device_ || !shape) {
        std::memset(where, 0, sizeof(where));
        return nullptr;
    }
    if (shape->number != roofNumber_) {
        roofNumber_ = shape->number;
        release(roofView_), release(roof_);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = shape->across, desc.Height = shape->along, desc.ArraySize = desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{shape->roofs.data(), shape->across * 4, 0};
        if (SUCCEEDED(device_->CreateTexture2D(&desc, &data, &roof_))) device_->CreateShaderResourceView(roof_, nullptr, &roofView_);
        roofWhere_[0] = shape->corner[0], roofWhere_[1] = shape->corner[1], roofWhere_[2] = 1.0f / shape->cell;
        roofWhere_[3] = roofView_ ? 1.0f : 0.0f;
    }
    std::memcpy(where, roofWhere_, sizeof(where));
    return roofView_;
}

ID3D11ShaderResourceView* WeatherEffects::draw(ID3D11ShaderResourceView* scene, ID3D11Texture2D* depth,
                                               ID3D11ShaderResourceView* depthView, const Projection& camera,
                                               const Orientation& view, const float (&air)[3], bool swapped) {
    const host::weather::State& w = host::weather::g_state;
    const float strength = w.strength, flash = w.flash;
    const int kind = w.kind;
    if (!w.stage || (strength <= 0.0f && flash <= 0.0f)) return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    depth->GetDesc(&desc);
    if (!ensureTargets(desc.Width, desc.Height)) return nullptr;

    Constants c{};
    const auto axis = [](float (&to)[4], const float (&from)[3]) { std::memcpy(to, from, sizeof(from)); };
    axis(c.right, view.right), axis(c.up, view.up), axis(c.ahead, view.ahead), axis(c.origin, view.origin);
    c.lens[0] = camera.px, c.lens[1] = camera.py, c.lens[2] = camera.a, c.lens[3] = camera.b;
    c.depth[0] = camera.zScale, c.depth[1] = camera.zOffset, c.depth[2] = 2.0f / float(desc.Width), c.depth[3] = 2.0f / float(desc.Height);
    const auto dot = [&](const float (&a)[3]) { return a[0] * view.origin[0] + a[1] * view.origin[1] + a[2] * view.origin[2]; };
    c.eye[0] = -dot(view.right), c.eye[1] = -dot(view.up), c.eye[2] = -dot(view.ahead), c.eye[3] = std::fmod(float(w.seconds), 600.0f);
    c.fall[0] = w.drift[0], c.fall[1] = w.fallen, c.fall[2] = w.drift[1], c.fall[3] = float(kind);
    c.way[0] = w.wind[0], c.way[1] = w.speed, c.way[2] = w.wind[1];
    const float amount = float(host::settings().weatherAmount) / 100.0f;
    c.way[3] = kind ? strength * amount : 0.0f;
    c.look[0] = flash, c.look[1] = w.flashX, c.look[2] = w.flashZ, c.look[3] = host::settings().sky == host::weather::kStormy ? 0.0f : 1.0f;
    for (int i = 0; i < 3; ++i) c.air[i] = std::pow(air[i], 2.2f);
    c.air[3] = swapped ? 1.0f : 0.0f;
    ID3D11ShaderResourceView* roof = roofs(c.roof);
    std::memcpy(c.box, host::weather::kBox, sizeof(host::weather::kBox));
    context_->UpdateSubresource(constants_, 0, nullptr, &c, 0, 0);

    ID3D11ShaderResourceView* none[4] = {};
    context_->PSSetShaderResources(0, 4, none);
    context_->VSSetShaderResources(0, 4, none);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->RSSetState(raster_);
    context_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, &constants_);
    context_->PSSetConstantBuffers(0, 1, &constants_);
    context_->PSSetSamplers(0, 1, &clamp_);
    context_->VSSetSamplers(0, 1, &clamp_);
    // How bright it is.
    context_->OMSetRenderTargets(1, &smallTarget_, nullptr);
    D3D11_VIEWPORT viewport{0, 0, 64, 32, 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->VSSetShader(shaders_->full, nullptr, 0);
    context_->PSSetShader(shaders_->small_, nullptr, 0);
    context_->PSSetShaderResources(0, 1, &scene);
    context_->Draw(3, 0);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->GenerateMips(smallView_);
    // The air, then what falls through it.
    ID3D11ShaderResourceView* views[4] = {scene, depthView, roof, smallView_};
    context_->OMSetRenderTargets(1, &pictureTarget_, nullptr);
    viewport.Width = float(desc.Width), viewport.Height = float(desc.Height);
    context_->RSSetViewports(1, &viewport);
    context_->PSSetShader(shaders_->air, nullptr, 0);
    context_->PSSetShaderResources(0, 4, views);
    context_->Draw(3, 0);
    if (c.way[3] > 0.0f) {
        const bool snow = kind == host::weather::kSnow;
        context_->OMSetBlendState(blend_, nullptr, 0xFFFFFFFF);
        context_->VSSetShader(shaders_->drops, nullptr, 0);
        context_->PSSetShader(snow ? shaders_->snow : shaders_->rain, nullptr, 0);
        context_->VSSetShaderResources(0, 4, views);
        context_->Draw(UINT((snow ? 14000.0f : 12000.0f) * c.way[3]) * 6, 0);
        context_->VSSetShaderResources(0, 4, none);
    }
    context_->PSSetShaderResources(0, 4, none);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    return pictureView_;
}

}  // namespace tz::gpu
