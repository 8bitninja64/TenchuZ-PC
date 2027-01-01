#include "surface_maps.h"

#include <d3d11.h>

#include <algorithm>
#include <cmath>

#ifndef _WIN32
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tz::gpu {
namespace surface_maps {
namespace {

constexpr int N = kDetailSize;

float hash(int x, int y, int seed) {
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(seed) * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xFFFFFF) / float(0xFFFFFF);
}
float ease(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
float mix(float a, float b, float t) { return a + (b - a) * t; }
float step(float from, float to, float x) {
    const float t = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
// Noise of 0..1 that repeats: u, v in 0..1 over the whole map, with `across` and `down` cells.
float noise(float u, float v, int across, int down, int seed) {
    const float x = u * float(across), y = v * float(down);
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    const float fx = ease(x - float(ix)), fy = ease(y - float(iy));
    const auto at = [&](int cx, int cy) {
        return hash(((cx % across) + across) % across, ((cy % down) + down) % down, seed);
    };
    return mix(mix(at(ix, iy), at(ix + 1, iy), fx), mix(at(ix, iy + 1), at(ix + 1, iy + 1), fx), fy);
}
float layered(float u, float v, int across, int down, int octaves, int seed, float gain = 0.5f) {
    float sum = 0.0f, weight = 1.0f, total = 0.0f;
    for (int i = 0; i < octaves; ++i, across *= 2, down *= 2, weight *= gain)
        sum += weight * noise(u, v, across, down, seed + i), total += weight;
    return sum / total;
}
// Distance to the nearest edge between cells (cracks), in cells.
float cellEdge(float u, float v, int cells, int seed) {
    const float x = u * float(cells), y = v * float(cells);
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    float first = 9.0f, second = 9.0f;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int cx = ix + dx, cy = iy + dy, wx = ((cx % cells) + cells) % cells, wy = ((cy % cells) + cells) % cells;
            const float px = float(cx) + hash(wx, wy, seed) - x, py = float(cy) + hash(wx, wy, seed + 1) - y;
            const float d = std::sqrt(px * px + py * py);
            if (d < first) second = first, first = d;
            else second = (std::min)(second, d);
        }
    return second - first;
}

// Round dots, one in some of the cells: 1 in the middle, 0 outside.
float dots(float u, float v, int cells, float share, int seed) {
    const float x = u * float(cells), y = v * float(cells);
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    float best = 0.0f;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
            const int cx = ix + dx, cy = iy + dy, wx = ((cx % cells) + cells) % cells, wy = ((cy % cells) + cells) % cells;
            if (hash(wx, wy, seed) > share) continue;
            const float px = float(cx) + hash(wx, wy, seed + 1) - x, py = float(cy) + hash(wx, wy, seed + 2) - y;
            const float size = 0.15f + 0.35f * hash(wx, wy, seed + 3);
            best = (std::max)(best, 1.0f - step(0.4f, 1.0f, std::sqrt(px * px + py * py) / size));
        }
    return best;
}

// Height (in texels), lightness around 0 and shine 0..1 at one place of a layer.
struct Point {
    float height, tone, shine;
};
Point wood(float u, float v) {
    // The grain wanders a little; fine fibres, wide bands, and short dark pores along it.
    const float bend = (layered(u, v, 2, 5, 3, 11) - 0.5f) * 0.045f, w = v + bend;
    const float fibre = layered(u, w, 5, 120, 2, 21, 0.7f) - 0.5f, band = layered(u, w, 1, 14, 3, 31) - 0.5f;
    const float pores = step(0.74f, 0.92f, noise(u, w, 14, 190, 41)) * step(0.40f, 0.7f, noise(u, w, 5, 24, 42));
    // Drying cracks: thin lines that follow the grain, a few per map.
    const float row = w * 7.0f, line = row - std::floor(row) - 0.5f + 0.10f * (noise(u, v, 9, 3, 51) - 0.5f);
    const int which = ((int(std::floor(row)) % 7) + 7) % 7;
    const float from = u - hash(which, 0, 52), along = from - std::floor(from);
    const float crack = (1.0f - step(0.008f, 0.030f, std::abs(line))) * step(0.0f, 0.10f, along) *
                        (1.0f - step(0.22f, 0.36f, along)) * (hash(which, 1, 53) < 0.6f ? 1.0f : 0.0f);
    const float worn = layered(u, v, 5, 7, 3, 61);
    return {1.5f * fibre + 1.4f * band - 0.6f * pores - 1.8f * crack,
            0.40f * fibre + 0.36f * band - 0.16f * pores - 0.45f * crack + 0.20f * (worn - 0.5f),
            0.45f + 0.5f * (worn - 0.5f) + 0.3f * fibre - 0.3f * crack};
}
Point plaster(float u, float v) {
    // Trowel marks, a sandy grain, pits, and hairline cracks here and there.
    const float trowel = layered(u, v, 3, 7, 3, 111) - 0.5f, sand = layered(u, v, 90, 90, 2, 121, 0.6f) - 0.5f;
    const float stains = layered(u, v, 4, 4, 4, 131) - 0.5f;
    const float pit = dots(u, v, 56, 0.07f, 141);
    const float wander = (layered(u, v, 16, 16, 2, 151) - 0.5f) * 0.03f;
    const float crack = (1.0f - step(0.0f, 0.030f, cellEdge(u + wander, v - wander, 4, 161))) *
                        step(0.52f, 0.62f, layered(u, v, 3, 3, 2, 171));
    return {3.2f * trowel + 1.3f * sand - 1.4f * pit - 2.6f * crack,
            0.42f * stains + 0.20f * trowel + 0.16f * sand - 0.20f * pit - 0.55f * crack, 0.14f + 0.1f * stains};
}
Point stone(float u, float v) {
    // Lumps of several sizes, grit, and a few cracks; wet hollows shine more.
    const float lumps = layered(u, v, 6, 6, 5, 211, 0.62f) - 0.5f, grit = layered(u, v, 70, 70, 2, 221, 0.7f) - 0.5f;
    const float pebble = dots(u, v, 34, 0.30f, 231);
    const float wander = (layered(u, v, 14, 14, 2, 251) - 0.5f) * 0.05f;
    const float crack = (1.0f - step(0.0f, 0.035f, cellEdge(u - wander, v + wander, 5, 261))) *
                        step(0.58f, 0.68f, layered(u, v, 4, 4, 2, 271));
    return {7.0f * lumps + 1.9f * grit + 1.5f * pebble - 3.0f * crack,
            0.60f * lumps + 0.30f * grit + 0.14f * pebble - 0.45f * crack, 0.40f - 0.9f * lumps};
}
Point cloth(float u, float v) {
    // Plain weave, 64 threads each way, uneven like hand-spun yarn.
    constexpr float kPi = 3.14159265f;
    const float x = u * 64.0f, y = v * 64.0f;
    const float across = std::sin(kPi * (x - std::floor(x))), down = std::sin(kPi * (y - std::floor(y)));
    const bool over = ((int(std::floor(x)) + int(std::floor(y))) & 1) != 0;
    const float yarn = over ? across * (0.55f + 0.45f * down) : down * (0.55f + 0.45f * across);
    const float slub = (over ? noise(u, v, 64, 12, 311) : noise(u, v, 12, 64, 312)) - 0.5f;
    const float worn = layered(u, v, 5, 5, 3, 321) - 0.5f;
    return {2.2f * yarn + 1.0f * slub, 0.42f * (yarn - 0.6f) + 0.30f * slub + 0.25f * worn, 0.20f};
}

uint8_t byte(float x) { return uint8_t(std::clamp(x, 0.0f, 1.0f) * 255.0f + 0.5f); }

// Box blur of a plane, edges repeated.
void blur(std::vector<float>& plane, int w, int h, int radius) {
    std::vector<float> line(size_t((std::max)(w, h)));
    const auto pass = [&](float* data, int count, int stride) {
        float sum = 0.0f;
        const auto at = [&](int i) { return data[size_t(std::clamp(i, 0, count - 1)) * stride]; };
        for (int i = -radius; i <= radius; ++i) sum += at(i);
        for (int i = 0; i < count; ++i) {
            line[size_t(i)] = sum / float(2 * radius + 1);
            sum += at(i + radius + 1) - at(i - radius);
        }
        for (int i = 0; i < count; ++i) data[size_t(i) * stride] = line[size_t(i)];
    };
    for (int y = 0; y < h; ++y) pass(&plane[size_t(y) * w], w, 1);
    for (int x = 0; x < w; ++x) pass(&plane[size_t(x)], h, w);
}

}  // namespace

std::vector<uint8_t> detailLayer(int layer) {
    std::vector<Point> points(size_t(N) * N);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x) {
            const float u = (float(x) + 0.5f) / N, v = (float(y) + 0.5f) / N;
            points[size_t(y) * N + x] = layer == 0 ? wood(u, v) : layer == 1 ? plaster(u, v) : layer == 2 ? stone(u, v) : cloth(u, v);
        }
    float mean = 0.0f;
    for (const Point& p : points) mean += p.tone / float(points.size());
    std::vector<uint8_t> texels(points.size() * 4);
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x) {
            const auto height = [&](int px, int py) { return points[size_t(py & (N - 1)) * N + (px & (N - 1))].height; };
            const Point& p = points[size_t(y) * N + x];
            uint8_t* out = &texels[(size_t(y) * N + x) * 4];
            out[0] = byte(0.502f + 0.25f * (height(x + 1, y) - height(x - 1, y)));
            out[1] = byte(0.502f + 0.25f * (height(x, y + 1) - height(x, y - 1)));
            out[2] = byte(0.502f + 0.5f * (p.tone - mean));
            out[3] = byte(p.shine);
        }
    return texels;
}

std::vector<uint8_t> materials(uint32_t format, uint32_t width, uint32_t height, const std::vector<uint8_t>& blocks) {
    if (format < 18 || format > 20) return {};
    const size_t bytes = format == 18 ? 8 : 16, colorAt = format == 18 ? 0 : 8;
    const int w = int((width + 3) / 4 * 4), h = int((height + 3) / 4 * 4), wide = w / 4;
    if (blocks.size() < size_t(wide) * (h / 4) * bytes) return {};
    const size_t count = size_t(w) * h;
    std::vector<float> red(count), green(count), blue(count);
    for (int by = 0; by < h / 4; ++by)
        for (int bx = 0; bx < wide; ++bx) {
            const uint8_t* b = &blocks[(size_t(by) * wide + bx) * bytes + colorAt];
            const uint32_t c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8, picks = b[4] | b[5] << 8 | b[6] << 16 | uint32_t(b[7]) << 24;
            float c[4][3];
            for (int k = 0; k < 2; ++k) {
                const uint32_t v = k ? c1 : c0;
                c[k][0] = float(v >> 11) / 31.0f, c[k][1] = float((v >> 5) & 63) / 63.0f, c[k][2] = float(v & 31) / 31.0f;
            }
            for (int k = 0; k < 3; ++k) {
                const bool three = format == 18 && c0 <= c1;
                c[2][k] = three ? 0.5f * (c[0][k] + c[1][k]) : (2.0f * c[0][k] + c[1][k]) / 3.0f;
                c[3][k] = three ? 0.0f : (c[0][k] + 2.0f * c[1][k]) / 3.0f;
            }
            for (int i = 0; i < 16; ++i) {
                const size_t at = size_t(by * 4 + i / 4) * w + size_t(bx * 4 + i % 4);
                const float* pick = c[(picks >> (i * 2)) & 3];
                red[at] = pick[0], green[at] = pick[1], blue[at] = pick[2];
            }
        }
    // Brightness, its local average and spread, and which way its edges run. Steps are limited, so the
    // rim of a frame does not pass for grain.
    std::vector<float> light(count), mean(count), square(count), along(count), down(count), counted(count), soft(count);
    for (size_t i = 0; i < count; ++i) light[i] = 0.3f * red[i] + 0.59f * green[i] + 0.11f * blue[i];
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            const float here = light[i] + 0.06f;
            const float gx = std::clamp((light[size_t(y) * w + (std::min)(x + 1, w - 1)] - light[size_t(y) * w + (std::max)(x - 1, 0)]) / here, -0.25f, 0.25f);
            const float gy = std::clamp((light[size_t((std::min)(y + 1, h - 1)) * w + x] - light[size_t((std::max)(y - 1, 0)) * w + x]) / here, -0.25f, 0.25f);
            // The rim of a frame is no grain: big steps do not count.
            const auto at = [&](int px, int py) { return light[size_t(std::clamp(py, 0, h - 1)) * w + std::clamp(px, 0, w - 1)] + 0.06f; };
            const float stepX = std::abs(at(x + 3, y) - at(x - 3, y)) / (std::min)(at(x + 3, y), at(x - 3, y));
            const float stepY = std::abs(at(x, y + 3) - at(x, y - 3)) / (std::min)(at(x, y + 3), at(x, y - 3));
            const float rim = 1.0f - step(0.5f, 1.0f, (std::max)(stepX, stepY));
            along[i] = gx * gx * rim, down[i] = gy * gy * rim, counted[i] = rim;
            mean[i] = light[i], square[i] = light[i] * light[i];
        }
    const int radius = (std::max)(2, (std::min)(w, h) / 40);
    soft = light;
    blur(soft, w, h, 1), blur(soft, w, h, 1);
    std::vector<float> wideAlong = along, wideDown = down;
    for (auto* plane : {&along, &down, &mean, &square, &counted}) blur(*plane, w, h, radius), blur(*plane, w, h, radius);
    for (auto* plane : {&wideAlong, &wideDown}) blur(*plane, w, h, radius * 4), blur(*plane, w, h, radius * 4);
    blur(red, w, h, radius), blur(green, w, h, radius), blur(blue, w, h, radius);

    std::vector<float> timbers(count), walls(count), earths(count), keeps(count), flats(count);
    for (size_t i = 0; i < count; ++i) {
        const float energy = (along[i] + down[i]) / (std::max)(counted[i], 0.25f), lean = (down[i] - along[i]) / (along[i] + down[i] + 1e-4f);
        const float wideLean = (wideDown[i] - wideAlong[i]) / (wideDown[i] + wideAlong[i] + 1e-4f);
        const float spread = std::sqrt((std::max)(0.0f, square[i] - mean[i] * mean[i])) / (mean[i] + 0.05f);
        const float high = (std::max)({red[i], green[i], blue[i]}), low = (std::min)({red[i], green[i], blue[i]});
        const float vivid = (high - low) / (high + 0.05f);
        const float leaves = step(0.02f, 0.06f, green[i] - (std::max)(red[i], blue[i])) ;
        const float painted = step(0.45f, 0.65f, vivid);
        const float dark = 1.0f - step(0.16f, 0.27f, soft[i]);
        const float brown = step(0.05f, 0.14f, red[i] - blue[i]) * (1.0f - step(0.66f, 0.80f, soft[i]));
        float timber = (std::max)(step(0.22f, 0.50f, std::abs(lean)) * step(0.0008f, 0.003f, energy), dark);
        timber = (std::max)(timber, brown * step(0.08f, 0.22f, std::abs(wideLean)));
        const float flat = step(0.30f, 0.42f, light[i]) * (1.0f - step(0.05f, 0.11f, spread));
        // A bright, even panel stays plaster right up to its dark frame.
        const float panel = step(0.0f, 0.10f, light[i] - 0.36f) * (1.0f - step(0.004f, 0.012f, energy));
        float wall = (std::max)(flat, 0.7f * panel) * (1.0f - timber);
        const float keep = (1.0f - leaves) * (1.0f - painted);
        timbers[i] = timber, walls[i] = wall, earths[i] = (1.0f - timber) * (1.0f - wall);
        keeps[i] = keep, flats[i] = (1.0f - 0.7f * painted) * (1.0f - step(0.66f, 0.80f, mean[i]));  // white paper has none
    }
    // Small patches take the material around them: a worn spot in a plank is wood still.
    std::vector<float> wideTimber = timbers, wideWall = walls, wideEarth = earths;
    for (auto* plane : {&wideTimber, &wideWall, &wideEarth}) blur(*plane, w, h, radius * 3), blur(*plane, w, h, radius * 3);
    std::vector<uint8_t> out(count * 4);
    for (size_t i = 0; i < count; ++i) {
        const float lean = (down[i] - along[i]) / (along[i] + down[i] + 1e-4f), energy = along[i] + down[i];
        const float wideLean = (wideDown[i] - wideAlong[i]) / (wideDown[i] + wideAlong[i] + 1e-4f);
        const float bright = step(0.30f, 0.40f, soft[i]);
        float timber = timbers[i], wall = walls[i], earth = earths[i];
        const float patch = earth * (1.0f - step(0.35f, 0.60f, wideEarth[i]));
        const float toWall = bright * step(-0.1f, 0.1f, wideWall[i] - wideTimber[i]);
        earth -= patch, wall += patch * toWall, timber += patch * (1.0f - toWall);
        // And a dark stone in a stone wall is stone.
        const float odd = timber * (1.0f - step(0.20f, 0.45f, wideTimber[i])) * step(0.35f, 0.6f, wideEarth[i]);
        timber -= odd, earth += odd;
        timber *= keeps[i], wall *= flats[i], earth *= keeps[i];
        const float sign = std::abs(lean) > 0.25f && energy > 0.0008f ? lean : 0.35f * lean + wideLean;
        const float horizontal = step(-0.12f, 0.12f, sign);
        out[i * 4 + 0] = byte(timber * horizontal);
        out[i * 4 + 1] = byte(timber * (1.0f - horizontal));
        out[i * 4 + 2] = byte(wall);
        out[i * 4 + 3] = byte(earth);
    }
    return out;
}

}  // namespace surface_maps

SurfaceMaps::~SurfaceMaps() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    ready_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SurfaceMaps::start() {
    if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
}

ID3D11ShaderResourceView* SurfaceMaps::detail() {
    std::lock_guard lock(mutex_);
    start();
    return detail_;
}

ID3D11ShaderResourceView* SurfaceMaps::material(uint64_t hash, bool& known) {
    std::lock_guard lock(mutex_);
    const auto it = materials_.find(hash);
    known = it != materials_.end();
    return known ? it->second : nullptr;
}

void SurfaceMaps::request(uint64_t hash, uint32_t format, uint32_t width, uint32_t height, std::vector<uint8_t> blocks) {
    {
        std::lock_guard lock(mutex_);
        start();
        materials_[hash] = nullptr;
        if (blocks.empty()) return;
        jobs_.push_back({hash, format, width, height, std::move(blocks)});
    }
    ready_.notify_one();
}

// An RGBA8 texture (an array when there are several layers) with all its mip levels.
ID3D11ShaderResourceView* SurfaceMaps::create(uint32_t width, uint32_t height, const std::vector<std::vector<uint8_t>>& layers) {
    std::vector<std::vector<uint8_t>> levels;
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    uint32_t count = 1;
    while ((std::max)(width, height) >> count) ++count;
    levels.reserve(layers.size() * count);
    for (const auto& layer : layers) {
        uint32_t w = width, h = height;
        for (uint32_t level = 0; level < count; ++level) {
            if (!level) {
                levels.push_back(layer);
            } else {
                const std::vector<uint8_t>& from = levels.back();
                const uint32_t nw = (std::max)(1u, w / 2), nh = (std::max)(1u, h / 2);
                std::vector<uint8_t> to(size_t(nw) * nh * 4);
                for (uint32_t y = 0; y < nh; ++y)
                    for (uint32_t x = 0; x < nw; ++x)
                        for (uint32_t c = 0; c < 4; ++c) {
                            const uint32_t x0 = (std::min)(x * 2, w - 1), x1 = (std::min)(x * 2 + 1, w - 1);
                            const uint32_t y0 = (std::min)(y * 2, h - 1), y1 = (std::min)(y * 2 + 1, h - 1);
                            to[(size_t(y) * nw + x) * 4 + c] =
                                uint8_t((from[(size_t(y0) * w + x0) * 4 + c] + from[(size_t(y0) * w + x1) * 4 + c] +
                                         from[(size_t(y1) * w + x0) * 4 + c] + from[(size_t(y1) * w + x1) * 4 + c] + 2) / 4);
                        }
                levels.push_back(std::move(to));
                w = nw, h = nh;
            }
            data.push_back({levels.back().data(), w * 4, 0});
        }
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width, desc.Height = height, desc.MipLevels = count, desc.ArraySize = UINT(layers.size());
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(device_->CreateTexture2D(&desc, data.data(), &texture))) return nullptr;
    device_->CreateShaderResourceView(texture, nullptr, &view);
    texture->Release();
    return view;
}

void SurfaceMaps::work() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
    setpriority(PRIO_PROCESS, pid_t(syscall(SYS_gettid)), 5);
#endif
    std::vector<std::vector<uint8_t>> layers;
    for (int layer = 0; layer < surface_maps::kDetailLayers; ++layer) layers.push_back(surface_maps::detailLayer(layer));
    ID3D11ShaderResourceView* made = create(surface_maps::kDetailSize, surface_maps::kDetailSize, layers);
    std::unique_lock lock(mutex_);
    detail_ = made;
    for (;;) {
        ready_.wait(lock, [&] { return stop_ || !jobs_.empty(); });
        if (stop_) return;
        const Job job = std::move(jobs_.front());
        jobs_.pop_front();
        lock.unlock();
        ID3D11ShaderResourceView* view = nullptr;
        if (auto texels = surface_maps::materials(job.format, job.width, job.height, job.blocks); !texels.empty())
            view = create((job.width + 3) / 4 * 4, (job.height + 3) / 4 * 4, {std::move(texels)});
        lock.lock();
        materials_[job.hash] = view;
    }
}

}  // namespace tz::gpu
