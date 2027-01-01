#include "gpu/d3d11/night_sky.h"

#include "gpu/d3d11/shader_cache.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace tz {
void logf(const char* format, ...);
}

namespace tz::gpu {
namespace {

constexpr const char* kSky = R"(
cbuffer Title : register(b0) { float4 g_title[256]; };  // the title's own for its sky
cbuffer Sky : register(b3) {
    float4 g_world[3];
    float4 g_pixel;  // 2 / size, kind, seconds
    float4 g_moon;   // direction, angular radius
    float4 g_flash;  // direction (level), brightness
    float4 g_bolt;   // brightness, seed, the whole sky's brightness, cloud drift
    float4 g_air;    // the stage's own color in the distance
};
Texture2D g_noise : register(t25);  // soft, soft (another), wisps, fine; repeats
SamplerState g_wrap : register(s13);
static const float PI = 3.14159265;

float Hash1(float2 p) { float3 q = frac(p.xyx * 0.1031); q += dot(q, q.yzx + 33.33); return frac((q.x + q.y) * q.z); }
float3 Hash3(float3 p) {
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}
// Stars lie in the cells of a cube around the eye. `near` is how wide a pixel is.
float3 Stars(float3 D, float cells, float share, float glow, float pixel, float time) {
    float3 a = abs(D);
    float face = a.x > a.y && a.x > a.z ? 0.0 : a.y > a.z ? 1.0 : 2.0;
    float3 q = face == 0.0 ? D.yzx : face == 1.0 ? D.zxy : D.xyz;
    face = face * 2.0 + (q.z < 0.0 ? 1.0 : 0.0);
    float2 at = q.xy / abs(q.z) * cells, cell = floor(at);
    float3 h = Hash3(float3(cell, face * 17.0 + cells));
    if (h.z > share) return 0.0;
    float rank = h.z / share;  // evenly spread: most are faint
    float3 k = Hash3(float3(cell.yx + 11.0, face * 5.0 + 3.0));
    float2 middle = (cell + 0.2 + 0.6 * h.xy) / cells;
    float3 S = normalize(float3(middle, q.z < 0.0 ? -1.0 : 1.0));
    float angle = length(cross(S, normalize(q)));
    float magnitude = 0.05 + pow(rank, 7.0) * 1.6 + 0.12 * rank;
    // No star is smaller than a pixel: it is dimmer instead, or it would blink as the camera turns.
    float real = glow * (0.6 + 0.8 * pow(rank, 7.0)), size = max(real, 0.62 * pixel);
    magnitude *= (real * real) / (size * size) * (pixel > real ? 1.7 : 1.0);
    float twinkle = 1.0 + 0.35 * sin(time * (1.5 + 4.0 * k.x) + k.y * 40.0) * (1.0 - 0.6 * saturate(D.y));
    float3 color = k.z < 0.25 ? float3(1.0, 0.82, 0.64) : k.z < 0.6 ? float3(1.0, 0.97, 0.93) : float3(0.72, 0.83, 1.0);
    return color * magnitude * twinkle * exp(-angle * angle / (size * size));
}
// Clouds lie in a flat layer: where the view meets it.
float2 Layer(float3 D, float curve) { return D.xz / (max(D.y, 0.0) + curve); }

float3 Starry(float3 D, float pixel, float time) {
    float up = saturate(D.y);
    float3 color = lerp(float3(0.0105, 0.0175, 0.036), float3(0.0016, 0.0032, 0.0105), pow(up, 0.55));
    // The Milky Way: a band across the sky, uneven, with dark lanes.
    float3 pole = normalize(float3(0.62, 0.42, -0.66)), side = normalize(cross(pole, float3(0, 1, 0))), ahead = cross(side, pole);
    float across = dot(D, pole), along = atan2(dot(D, side), dot(D, ahead)) / (2.0 * PI);
    float2 uv = float2(along * 3.0, across * 0.9);
    float4 n = g_noise.SampleGrad(g_wrap, uv, pixel * 0.6, pixel * 0.6), m = g_noise.SampleGrad(g_wrap, uv * 3.0 + 0.37, pixel * 1.6, pixel * 1.6);
    float band = exp(-across * across * 26.0), heart = exp(-across * across * 130.0);
    float lanes = smoothstep(0.42, 0.68, n.x * 0.65 + m.y * 0.35 + 0.10 * heart);
    float milk = band * (0.30 + 0.9 * n.y * n.y + 0.5 * m.x * n.y) * (1.0 - 0.75 * lanes * heart) + 0.25 * heart * (1.0 - lanes);
    float air = smoothstep(0.02, 0.35, D.y);
    color += milk * air * float3(0.0165, 0.0200, 0.0310) + heart * (1.0 - lanes) * air * float3(0.0120, 0.0075, 0.0050);
    float3 stars = Stars(D, 46.0, 0.30, 0.00115, pixel, time) * 1.1 + Stars(D, 110.0, 0.16 + 0.34 * band, 0.00070, pixel, time) * 0.42;
    return color + stars * smoothstep(0.0, 0.22, D.y) * 0.62;
}

float3 Moonlit(float3 D, float pixel, float time) {
    float up = saturate(D.y);
    float3 moon = g_moon.xyz;
    float toward = dot(D, moon), angle = acos(clamp(toward, -1.0, 1.0));
    float3 color = lerp(float3(0.018, 0.029, 0.054), float3(0.0035, 0.0068, 0.0185), pow(up, 0.5));
    // The air around the moon glows.
    color += float3(0.60, 0.72, 0.95) * (0.050 * exp(-angle * 7.0) + 0.022 * exp(-angle * 2.2));
    float3 stars = Stars(D, 46.0, 0.22, 0.00115, pixel, time) * 0.5 * smoothstep(0.0, 0.3, D.y) * smoothstep(0.10, 0.9, angle);
    // The disc: bright, with its dark plains and a few rays and craters.
    float3 right = normalize(cross(float3(0, 1, 0), moon)), top = cross(moon, right);
    float2 face = float2(dot(D, right), dot(D, top)) / g_moon.w;
    float r = length(face), edge = pixel / g_moon.w, disc = toward > 0.0 ? 1.0 - smoothstep(1.0 - edge, 1.0 + edge, r) : 0.0;
    float3 ball = 0.0;
    [branch] if (disc > 0.0) {
        float2 p = face * (1.0 + 0.14 * r * r);
        float4 a = g_noise.SampleLevel(g_wrap, p * 0.16 + float2(0.31, 0.64), 0), b = g_noise.SampleLevel(g_wrap, p * 0.47 + 0.11, 0);
        float plains = smoothstep(0.40, 0.60, a.x * 0.72 + b.y * 0.28 - 0.10 * dot(p, float2(0.4, -0.75)));
        float shade = lerp(1.0, 0.56, plains) * (0.90 + 0.22 * b.w);
        float2 ray = p - float2(-0.18, -0.68);
        shade += 0.24 * exp(-dot(ray, ray) * 26.0) + 0.10 * exp(-length(ray) * 2.4) * smoothstep(0.55, 0.8, g_noise.SampleLevel(g_wrap, float2(atan2(ray.y, ray.x) * 0.9, 0.2), 1).y);
        ball = float3(1.0, 0.965, 0.89) * shade * (0.84 + 0.16 * sqrt(saturate(1.0 - r * r))) * 0.94;
    }
    // Thin clouds drift past, in two layers. Near the moon they are lit through and glow.
    float2 drift = float2(1.0, 0.35) * g_bolt.w, at = Layer(D, 0.16), width = pixel * (1.0 + dot(at, at)) * 0.5;
    float2 bend = (g_noise.SampleGrad(g_wrap, at * 0.05 + drift * 0.4, width.x * 0.05, width.x * 0.05).xy - 0.5) * 0.55;
    float high = g_noise.SampleGrad(g_wrap, (at * float2(0.085, 0.17) + bend * 0.20) + drift, width.x * 0.2, width.x * 0.2).z;
    float low = g_noise.SampleGrad(g_wrap, (at * 0.070 + bend * 0.12) + drift * 1.7 + 0.43, width.x * 0.1, width.x * 0.1).x;
    float torn = g_noise.SampleGrad(g_wrap, at * 0.31 + bend * 0.5 + drift * 2.3, width.x * 0.35, width.x * 0.35).y;
    float veil = smoothstep(0.30, 0.90, high) * 0.70, bank = smoothstep(0.44, 0.74, low * 0.78 + torn * 0.27);
    float cover = saturate(veil + bank * 0.85) * smoothstep(0.015, 0.16, D.y);
    float through = exp(-angle * 9.0) * 1.25 + exp(-angle * 2.6) * 0.20;
    float3 cloud = float3(0.0310, 0.0410, 0.0620) + float3(0.62, 0.72, 0.90) * through * lerp(0.42, 0.20, bank);
    // A rim of light where a bank gets thin.
    cloud += float3(0.50, 0.56, 0.66) * through * bank * (1.0 - bank) * 0.9;
    color = lerp(color + stars * (1.0 - cover), cloud, cover * 0.86);
    return color + ball * disc * (1.0 - 0.80 * saturate(veil * 0.7 + bank)) + ball * disc * 0.08;
}

// How far along a jagged line goes to the side.
float Jag(float h, float seed) {
    float sum = 0.0, size = 1.0, scale = 5.0;
    [unroll] for (int i = 0; i < 5; ++i) {
        float x = h * scale, cell = floor(x), f = x - cell;
        sum += size * (lerp(Hash1(float2(cell, seed + i * 7.1)), Hash1(float2(cell + 1.0, seed + i * 7.1)), f) - 0.5);
        size *= 0.52, scale *= 2.15;
    }
    return sum;
}
float Strand(float2 at, float bottom, float top, float2 from, float lean, float wild, float seed, float pixel) {
    if (at.y < bottom || at.y > top) return 0.0;
    float way = top - at.y, x = from.x + lean * way + wild * (Jag(at.y * 2.4, seed) - Jag(top * 2.4, seed));
    float d = abs(at.x - x) * 0.62, thin = 0.0011 * (0.35 + 0.65 * saturate((at.y - bottom) / max(top - bottom, 1e-3))), w = max(thin, 0.55 * pixel);
    return thin / w * exp(-d * d / (w * w)) + 0.085 * exp(-d / 0.0085) + 0.022 * exp(-d / 0.05);
}
float3 Storm(float3 D, float pixel, float time) {
    float up = saturate(D.y);
    float2 drift = float2(1.0, 0.45) * g_bolt.w * 3.2, at = Layer(D, 0.20);
    float width = pixel * (1.0 + dot(at, at)) * 0.5;
    float2 bend = g_noise.SampleGrad(g_wrap, at * 0.045 + drift * 0.5, width * 0.05, width * 0.05).xy - 0.5;
    float a = g_noise.SampleGrad(g_wrap, at * 0.105 + bend * 0.26 + drift, width * 0.105, width * 0.105).x;
    float b = g_noise.SampleGrad(g_wrap, at * 0.230 + bend * 0.50 + drift * 1.6 + 0.21, width * 0.23, width * 0.23).y;
    float c = g_noise.SampleGrad(g_wrap, at * 0.580 + bend * 0.90 + drift * 2.2 + 0.57, width * 0.58, width * 0.58).w;
    float thick = a * 0.60 + b * 0.30 + c * 0.14;
    // Seen from below: thick cloud is dark, the gaps between are a little lighter.
    float dark = smoothstep(0.34, 0.70, thick), heavy = smoothstep(0.52, 0.80, thick);
    float3 color = lerp(float3(0.0480, 0.0570, 0.0710), float3(0.0090, 0.0115, 0.0165), dark) * (1.0 - 0.50 * heavy);
    color *= lerp(1.0, 0.78, up);
    color = lerp(float3(0.0165, 0.0205, 0.0275), color, smoothstep(0.0, 0.22, D.y));
    // Lightning: the clouds light up from inside, most around it, and the bolt under them.
    [branch] if (g_flash.w > 0.001) {
        float3 level = normalize(float3(D.x, 0.0, D.z) + 1e-5);
        float side = acos(clamp(dot(level, g_flash.xyz), -1.0, 1.0)), away = length(float2(side, D.y - 0.42));
        float inside = (0.30 + 1.1 * (1.0 - dark) + 0.5 * b) * (1.0 - 0.45 * heavy);
        color += float3(0.60, 0.68, 0.92) * g_flash.w * inside * (0.62 * exp(-away * 2.6) + 0.085) * smoothstep(-0.05, 0.12, D.y);
        [branch] if (g_bolt.x > 0.001 && side < 1.0 && D.y > -0.02) {
            float sign = dot(level, float3(g_flash.z, 0.0, -g_flash.x)) < 0.0 ? -1.0 : 1.0, seed = g_bolt.y;
            float2 p = float2(side * sign, asin(clamp(D.y, -1.0, 1.0)));
            float top = 0.50 + 0.12 * Hash1(float2(seed, 3.0)), lean = (Hash1(float2(seed, 5.0)) - 0.5) * 0.45, wild = 0.17;
            float line_ = Strand(p, 0.0, top, 0.0, lean, wild, seed, pixel);
            [unroll] for (int i = 0; i < 3; ++i) {
                float h = top * (0.35 + 0.18 * i + 0.14 * Hash1(float2(seed, 11.0 + i)));
                float x = lean * (top - h) + wild * (Jag(h * 2.4, seed) - Jag(top * 2.4, seed));
                float way = (Hash1(float2(seed, 21.0 + i)) - 0.5) * 2.6;
                line_ += 0.42 * Strand(p, h * (0.30 + 0.35 * Hash1(float2(seed, 31.0 + i))), h, x, way + (way < 0.0 ? -0.35 : 0.35), wild * 0.8, seed + 40.0 + i * 9.0, pixel);
            }
            color += float3(0.80, 0.86, 1.0) * line_ * g_bolt.x * (1.0 - 0.85 * smoothstep(top * 0.72, top, p.y)) * 1.25;
        }
    }
    return color;
}

struct Interpolators { float4 position : SV_Position; float4 t[16] : TEXCOORD0; };
float4 main(Interpolators input) : SV_Target {
    float4 p = input.position;
    float3 at = float3(p.x * g_pixel.x - 1.0, 1.0 - p.y * g_pixel.y, 1.0);
    float3 D = normalize(float3(dot(g_world[0].xyz, at), dot(g_world[1].xyz, at), dot(g_world[2].xyz, at)));
    float pixel = 0.5 * length(fwidth(D));
    float3 color = g_pixel.z < 1.5 ? Starry(D, pixel, g_pixel.w) : g_pixel.z < 2.5 ? Moonlit(D, pixel, g_pixel.w) : Storm(D, pixel, g_pixel.w);
    // (interpolator 7: the light the title's air scatters on the way to its sky, if this stage has air.)
    float3 haze = g_title[5].x != 0.0 ? pow(saturate(input.t[7].rgb), 2.2) : g_air.rgb;
    float3 air = haze * (g_pixel.z > 2.5 ? 0.75 : 1.0) + float3(0.60, 0.68, 0.92) * (g_pixel.z > 2.5 ? g_flash.w * 0.07 : 0.0);
    // Low in the sky lies the air the distant scenery fades into.
    color = lerp(color, g_pixel.z > 2.5 ? air : max(color, air), 0.85 * exp(-max(D.y, 0.0) * 11.0));
    color = pow(saturate(color * g_bolt.z), 1.0 / 2.2);
    // Dark slopes show steps in eight bits: a grain smaller than one hides them.
    color += (Hash1(p.xy + frac(g_pixel.w) * 61.0) - 0.5) / 255.0;
    return float4(color, 1.0);
}
)";

// Repeating value noise: n cells across the picture.
struct Noise {
    std::vector<float> value;
    int cells;
    Noise(int n, uint32_t seed) : value(size_t(n) * n), cells(n) {
        for (float& v : value) {
            seed = seed * 1664525u + 1013904223u;
            uint32_t h = seed;
            h ^= h >> 15, h *= 2246822519u, h ^= h >> 13;
            v = float(h >> 8) / 16777215.0f;
        }
    }
    float at(float x, float y) const {  // 0 to 1 across
        x *= float(cells), y *= float(cells);
        const int ix = int(std::floor(x)), iy = int(std::floor(y));
        float fx = x - float(ix), fy = y - float(iy);
        fx = fx * fx * fx * (fx * (fx * 6 - 15) + 10), fy = fy * fy * fy * (fy * (fy * 6 - 15) + 10);
        const auto cell = [&](int a, int b) {
            return value[size_t((b % cells + cells) % cells) * cells + size_t((a % cells + cells) % cells)];
        };
        const float top = cell(ix, iy) + (cell(ix + 1, iy) - cell(ix, iy)) * fx;
        const float low = cell(ix, iy + 1) + (cell(ix + 1, iy + 1) - cell(ix, iy + 1)) * fx;
        return top + (low - top) * fy;
    }
};

}  // namespace

const char* NightSky::source() { return kSky; }

ID3D11PixelShader* NightSky::createShader(ID3D11Device* device) {
    ID3DBlob* errors = nullptr;
    ID3D11PixelShader* shader = nullptr;
    if (ID3DBlob* code = shader_cache::compile(kSky, "ps_5_0", &errors)) {
        device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
        code->Release();
    } else {
        logf("[sky] the shader did not compile: %s", errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
    }
    if (errors) errors->Release();
    return shader;
}

ID3D11ShaderResourceView* NightSky::createNoise(ID3D11Device* device) {
    constexpr int kSize = 512, kLevels = 10;
    std::vector<Noise> layers;
    for (int set = 0; set < 3; ++set)
        for (int i = 0; i < 7; ++i) layers.emplace_back(4 << i, uint32_t(977 * set + 131 * i + 5));
    std::vector<float> field[4];
    for (auto& f : field) f.resize(size_t(kSize) * kSize);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            const float u = (float(x) + 0.5f) / kSize, v = (float(y) + 0.5f) / kSize;
            float soft = 0, other = 0, wisps = 0, fine = 0, weight = 0.5f;
            for (int i = 0; i < 7; ++i, weight *= 0.5f) {
                soft += weight * layers[i].at(u, v);
                other += weight * layers[7 + i].at(u, v);
                const float ridge = 1.0f - std::fabs(2.0f * layers[14 + i].at(u, v) - 1.0f);
                wisps += weight * ridge * ridge;
                if (i >= 2) fine += weight * 4.0f * layers[i].at(u + 0.37f, v + 0.21f);
            }
            const size_t at = size_t(y) * kSize + x;
            field[0][at] = soft, field[1][at] = other, field[2][at] = wisps, field[3][at] = fine;
        }
    // Each over its whole range, so that the shader's thresholds mean shares of it.
    std::vector<std::vector<uint8_t>> levels(kLevels);
    levels[0].resize(size_t(kSize) * kSize * 4);
    for (int c = 0; c < 4; ++c) {
        const auto [low, high] = std::minmax_element(field[c].begin(), field[c].end());
        const float base = *low, span = *high - *low;
        for (size_t i = 0; i < field[c].size(); ++i) levels[0][i * 4 + c] = uint8_t((field[c][i] - base) / span * 255.0f + 0.5f);
    }
    D3D11_SUBRESOURCE_DATA data[kLevels]{};
    for (int level = 0, size = kSize; level < kLevels; ++level, size /= 2) {
        if (level) {
            levels[level].resize(size_t(size) * size * 4);
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x)
                    for (int c = 0; c < 4; ++c) {
                        const auto& from = levels[level - 1];
                        const size_t a = (size_t(y) * 2 * size * 2 + size_t(x) * 2) * 4 + c, row = size_t(size) * 2 * 4;
                        levels[level][(size_t(y) * size + x) * 4 + c] = uint8_t((from[a] + from[a + 4] + from[a + row] + from[a + row + 4] + 2) / 4);
                    }
        }
        data[level] = {levels[level].data(), UINT(size * 4), 0};
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = kSize;
    desc.MipLevels = kLevels;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    if (SUCCEEDED(device->CreateTexture2D(&desc, data, &texture))) {
        device->CreateShaderResourceView(texture, nullptr, &view);
        texture->Release();
    }
    return view;
}

}  // namespace tz::gpu
