#include "kernel/stage_scene.h"

#include "gpu/stage_models.h"
#include "host/settings.h"
#include "host/stage_ground.h"
#include "host/weather.h"
#include "kernel/kernel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

namespace tz::stage_scene {
namespace {

// The stage object: its number at 0x833B1D78, the object at 0x833B1D7C (made by sub_823C93B0). In it the
// number of models (+16), the models (+28, pointers) and their 48-byte descriptions (+656; flags first).
constexpr uint32_t kStage = 0x833B1D7C;
constexpr uint32_t kMainLight = 0x833ADE60;  // the way the light goes

bool isHeap(uint32_t address) { return address >= 0x40000000 && address < 0x70000000 && !(address & 3); }
bool isStatic(uint32_t address) { return address >= 0x82000000 && address < 0x82260000 && !(address & 3); }
float loadFloat(uint32_t address) {
    const uint32_t bits = load32(address);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}

// Where a vertex or index buffer's fetch constant (+24) points in physical memory.
uint32_t bufferAddress(uint32_t buffer) {
    const uint32_t address = load32(buffer + 24) & ~3u;
    // 0xE0000000 is a view of physical memory from its second page on.
    return address >= 0xE0000000 ? (address & 0x1FFFFFFF) + 0x1000 : address & 0x1FFFFFFF;
}

// The D3DX mesh of a model, or 0. The model holds its mesh at +408, that a D3DX mesh at +44, and that
// the vertex buffer at +824 and the index buffer at +844; its fetch constant (+24) has the address.
uint32_t meshOf(uint32_t model) {
    if (!isHeap(model)) return 0;
    const uint32_t mesh = load32(model + 408);
    if (!isHeap(mesh)) return 0;
    const uint32_t d3dx = load32(mesh + 44);
    if (!isHeap(d3dx) || load32(d3dx) != 0x821EA6E8) return 0;
    return isHeap(load32(d3dx + 824)) ? d3dx : 0;
}
uint32_t vertexData(uint32_t model) {
    const uint32_t mesh = meshOf(model);
    return mesh ? bufferAddress(load32(mesh + 824)) : 0;
}

void noteSky() {
    gpu::StageSky& sky = gpu::g_stageSky;
    int count = 0;
    const uint32_t stage = load32(kStage);
    if (isHeap(stage) && isStatic(load32(stage))) {
        const uint32_t models = load32(stage + 16), about = load32(stage + 656);
        if (models <= 32 && (isHeap(about) || (about >= 0x82000000 && about < 0x83500000)))
            for (uint32_t i = 0; i < models && count < gpu::StageSky::kMost; ++i) {
                const uint32_t flags = load32(about + i * 48);
                if (!(flags & 0xC00)) continue;
                const uint32_t vertices = vertexData(load32(stage + 28 + i * 4));
                if (!vertices) continue;
                sky.part[count] = !(flags & 1) ? gpu::SkyPart::Dome : flags & 0x10000000 ? gpu::SkyPart::Clouds : gpu::SkyPart::Ring;
                if (sky.vertices[count].exchange(vertices) != vertices)
                    TZ_TRACE("sky", "[sky] model %u flags %08X vertices %08X", i, flags, vertices);
                ++count;
            }
    }
    for (; count < gpu::StageSky::kMost; ++count) sky.vertices[count] = 0;
    for (int i = 0; i < 3; ++i) sky.light[i] = -loadFloat(kMainLight + uint32_t(i) * 4);
}

// ---- The stage's shape (gpu/stage_models.h) ----------------------------------------------------------

struct RawModel {
    std::vector<uint8_t> vertices, indices;
    uint32_t stride = 0;
    bool tree = false;  // leaves keep nothing dry
};

uint32_t big32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

void makeRoofs(gpu::StageShape& shape, const std::vector<bool>& leaves) {
    // Squares of 20 units, larger ones on stages that would need more than 2048 of them.
    const float width = shape.high[0] - shape.low[0], depth = shape.high[2] - shape.low[2];
    shape.cell = (std::max)(20.0f, (std::max)(width, depth) / 2040.0f);
    shape.corner[0] = shape.low[0] - shape.cell, shape.corner[1] = shape.low[2] - shape.cell;
    shape.across = uint32_t(width / shape.cell) + 3, shape.along = uint32_t(depth / shape.cell) + 3;
    shape.roofs.assign(size_t(shape.across) * shape.along, gpu::StageShape::kOpen);
    for (size_t t = 0; t + 2 < shape.corners.size(); t += 3) {
        float x[3], y[3], z[3];
        for (int i = 0; i < 3; ++i) {
            const float* p = &shape.points[size_t(shape.corners[t + i]) * 3];
            x[i] = (p[0] - shape.corner[0]) / shape.cell - 0.5f, y[i] = p[1], z[i] = (p[2] - shape.corner[1]) / shape.cell - 0.5f;
        }
        const float area = (x[1] - x[0]) * (z[2] - z[0]) - (x[2] - x[0]) * (z[1] - z[0]);
        if (std::fabs(area) < 1e-4f || leaves[t / 3]) continue;  // upright
        const int left = (std::max)(0, int(std::ceil((std::min)({x[0], x[1], x[2]})))), right = (std::min)(int(shape.across) - 1, int((std::max)({x[0], x[1], x[2]})));
        const int top = (std::max)(0, int(std::ceil((std::min)({z[0], z[1], z[2]})))), bottom = (std::min)(int(shape.along) - 1, int((std::max)({z[0], z[1], z[2]})));
        for (int v = top; v <= bottom; ++v)
            for (int u = left; u <= right; ++u) {
                const float b = ((float(u) - x[0]) * (z[2] - z[0]) - (x[2] - x[0]) * (float(v) - z[0])) / area;
                const float c = ((x[1] - x[0]) * (float(v) - z[0]) - (float(u) - x[0]) * (z[1] - z[0])) / area;
                if (b < -1e-4f || c < -1e-4f || b + c > 1.0001f) continue;
                float& roof = shape.roofs[size_t(v) * shape.across + size_t(u)];
                roof = (std::max)(roof, y[0] + b * (y[1] - y[0]) + c * (y[2] - y[0]));
            }
    }
}

uint32_t g_wantedShape = 0;  // the newest asked for (g_stageShapeMutex): a late thread must not bring back an old stage

void makeShape(std::vector<RawModel> models, uint32_t number) {
    const auto start = std::chrono::steady_clock::now();
    auto shape = std::make_shared<gpu::StageShape>();
    shape->number = number;
    for (int i = 0; i < 3; ++i) shape->low[i] = 1e9f, shape->high[i] = -1e9f;
    std::vector<bool> leaves;  // for each triangle
    for (const RawModel& model : models) {
        const uint32_t first = uint32_t(shape->points.size() / 3), count = uint32_t(model.vertices.size() / model.stride);
        for (uint32_t v = 0; v < count; ++v)
            for (int i = 0; i < 3; ++i) {
                const uint32_t bits = big32(&model.vertices[size_t(v) * model.stride + size_t(i) * 4]);
                float value;
                std::memcpy(&value, &bits, 4);
                if (!(std::fabs(value) < 1e6f)) value = 0.0f;
                shape->points.push_back(value);
            }
        for (size_t at = 0; at + 6 <= model.indices.size(); at += 6) {
            uint32_t corner[3];
            for (size_t i = 0; i < 3; ++i) corner[i] = uint32_t(model.indices[at + i * 2]) << 8 | model.indices[at + i * 2 + 1];
            if (corner[0] >= count || corner[1] >= count || corner[2] >= count) continue;
            if (corner[0] == corner[1] || corner[1] == corner[2] || corner[2] == corner[0]) continue;
            leaves.push_back(model.tree);
            for (const uint32_t c : corner) {
                shape->corners.push_back(first + c);
                for (int i = 0; i < 3; ++i) {
                    const float value = shape->points[size_t(first + c) * 3 + size_t(i)];
                    shape->low[i] = (std::min)(shape->low[i], value), shape->high[i] = (std::max)(shape->high[i], value);
                }
            }
        }
    }
    if (!shape->corners.empty()) makeRoofs(*shape, leaves), shape->tree.build(shape->points, shape->corners, leaves);
    logf("[stage] shape of %zu models: %zu triangles, %.0f x %.0f x %.0f, %.0f ms", models.size(), shape->corners.size() / 3,
         shape->high[0] - shape->low[0], shape->high[1] - shape->low[1], shape->high[2] - shape->low[2],
         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    std::lock_guard lock(gpu::g_stageShapeMutex);
    if (shape->number == g_wantedShape && !shape->corners.empty()) gpu::g_stageShape = std::move(shape);
}

// Copies the stage's models once they are all there and have stayed the same for half a second.
void noteShape() {
    const host::Settings& s = host::settings();
    const bool wanted = s.weather != 0 || s.realTimeLight != 0;
    static uint64_t seen = 0, made = 0;
    static int same = 0;
    static uint32_t number = 0;
    struct Part { uint32_t vertices, size, stride, indices, indexSize; };
    Part parts[32];
    uint32_t flagsOf[32];
    uint32_t count = 0;
    bool whole = false;
    uint64_t key = 1469598103934665603ull;
    const uint32_t stage = load32(kStage);
    if (isHeap(stage) && isStatic(load32(stage))) {
        const uint32_t models = load32(stage + 16), about = load32(stage + 656);
        if (models && models <= 32 && (isHeap(about) || (about >= 0x82000000 && about < 0x83500000))) {
            for (uint32_t i = 0; i < models; ++i) {
                const uint32_t mesh = meshOf(load32(stage + 28 + i * 4));
                if (!mesh || !isHeap(load32(mesh + 844))) continue;
                if (load32(about + i * 48) & 0xC00) continue;
                const uint32_t vertices = load32(mesh + 824), indices = load32(mesh + 844), stride = load32(mesh + 828);
                const Part part{bufferAddress(vertices), load32(mesh + 832) * stride, stride, bufferAddress(indices), load32(indices + 28)};
                if (stride < 12 || stride > 256 || part.size > 0x4000000 || part.indexSize > 0x2000000) continue;
                parts[count++] = part;
                whole = true;
                flagsOf[count - 1] = load32(about + i * 48);
                for (const uint32_t v : {part.vertices, part.size, part.indices, part.indexSize}) key = (key ^ v) * 1099511628211ull;
            }
        }
    }
    host::weather::g_state.stage = whole;
    if (!whole || !count) {
        seen = 0;
        if (made) {
            made = 0;
            std::lock_guard lock(gpu::g_stageShapeMutex);
            g_wantedShape = 0;
            gpu::g_stageShape = nullptr;
        }
        return;
    }
    same = key == seen ? same + 1 : 0;
    seen = key;
    if (!wanted || key == made || same < 15) return;
    made = key;
    std::vector<RawModel> raw(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* vertices = memory->host(Memory::fromPhysical(parts[i].vertices));
        const uint8_t* indices = memory->host(Memory::fromPhysical(parts[i].indices));
        raw[i].stride = parts[i].stride;
        raw[i].tree = (flagsOf[i] & 0x00400000) && parts[i].stride == 60;  // cut-out pictures, the trees' vertices
        raw[i].vertices.assign(vertices, vertices + parts[i].size);
        raw[i].indices.assign(indices, indices + parts[i].indexSize);
    }
    for (uint32_t i = 0; i < count; ++i) TZ_TRACE("sky", "[stage] part flags %08X stride %u vertices %u triangles %u", flagsOf[i], parts[i].stride, parts[i].size / parts[i].stride, parts[i].indexSize / 6);
    {
        std::lock_guard lock(gpu::g_stageShapeMutex);
        g_wantedShape = ++number;
    }
    std::thread(makeShape, std::move(raw), number).detach();
}

// Own random numbers: the title's must go on as they would.
float chance() {
    static uint32_t state = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) | 1;
    state ^= state << 13, state ^= state >> 17, state ^= state << 5;
    return float(state >> 8) / 16777216.0f;
}

void moveWeather() {
    host::weather::State& w = host::weather::g_state;
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float step = (std::min)(std::chrono::duration<float>(now - last).count(), 0.1f);  // a pause does not count
    last = now;
    const host::Settings& s = host::settings();
    const float seconds = std::fmod(w.seconds + step, 36000.0f);
    w.seconds = seconds;
    w.gust = 0.5f + 0.28f * std::sin(seconds * 0.37f) + 0.22f * std::sin(seconds * 0.83f + 1.3f);

    // Rain and snow start and stop over some seconds; one stops before the other starts.
    const float wanted = s.weather == w.kind ? 1.0f : 0.0f;
    w.strength = std::clamp(w.strength + (wanted > w.strength ? step / 2.5f : -step / 1.5f), 0.0f, 1.0f);
    if (w.strength <= 0.0f) w.kind = int(s.weather);

    // Where the drops are: all fall and drift together, so the picture needs no list of them.
    const bool snow = w.kind == host::weather::kSnow, storming = w.kind == host::weather::kStorm;
    const float gust = w.gust, angle = 0.7f + 0.35f * std::sin(seconds * 0.09f);
    const float speed = snow ? 105.0f : storming ? 1150.0f : 950.0f;
    const float blow = snow ? 40.0f + 70.0f * gust : storming ? 220.0f + 330.0f * gust : 60.0f + 110.0f * gust;
    w.speed = speed, w.wind[0] = blow * std::cos(angle), w.wind[1] = blow * std::sin(angle);
    w.fallen = std::fmod(w.fallen + speed * step, host::weather::kBox[1] * 64.0f);
    w.drift[0] = std::fmod(w.drift[0] + w.wind[0] * step, host::weather::kBox[0]);
    w.drift[1] = std::fmod(w.drift[1] + w.wind[1] * step, host::weather::kBox[2]);
    // The ground gets wet or white slowly, but a stage entered in the rain or snow is so already.
    static bool there = false;
    const bool entered = w.stage && !there;
    there = w.stage;
    const float wet = s.weather == host::weather::kRain || s.weather == host::weather::kStorm ? 1.0f : 0.0f;
    const float white = s.weather == host::weather::kSnow ? 0.45f + 0.55f * float(s.weatherAmount) / 100.0f : 0.0f;
    const auto approach = [&](float now, float goal, float rise, float fall) {
        return entered ? goal : goal > now ? (std::min)(goal, now + step / rise) : (std::max)(goal, now - step / fall);
    };
    w.soaked = approach(w.soaked, wet, 9.0f, 14.0f);
    w.cover = approach(w.cover, white, 18.0f, 8.0f);
    // How open it is around the player.
    static float outdoors = 1.0f;
    if (host::g_playerKnown && w.strength > 0.0f)
        if (const auto shape = gpu::stageShape()) {
            const float x = host::g_playerPosition[0], y = host::g_playerPosition[1] + 150.0f, z = host::g_playerPosition[2];
            float open = shape->open(x, y, z) ? 3.0f : 0.0f;
            for (int ring = 1; ring <= 2; ++ring)
                for (int i = 0; i < 6; ++i) {
                    const float a = float(i) * 1.0471976f + float(ring) * 0.5f, reach = ring == 1 ? 280.0f : 800.0f;
                    open += shape->open(x + reach * std::cos(a), y, z + reach * std::sin(a)) ? 1.0f : 0.0f;
                }
            outdoors += (open / 15.0f - outdoors) * (std::min)(1.0f, step * 3.0f);
        }
    w.outdoors = outdoors;

    // Lightning: one or two pulses, the thunder after it the later and softer the farther away it was.
    static float next = 4.0f, since = 100.0f, second = 0.0f, distance = 1.0f, thunderIn = -1.0f;
    static bool seen = false;
    const bool storm = (s.weather == host::weather::kStorm || s.sky == host::weather::kStormy);
    since += step;
    if (w.strike.exchange(false)) next = 0.0f;  // the control command "strike"
    if (!storm) next = (std::max)(next, 3.0f);
    else if ((next -= step) <= 0.0f) {
        next = 7.0f + 16.0f * chance();
        since = 0.0f;
        second = chance() < 0.6f ? 0.38f + 0.2f * chance() : 0.0f;  // never more than two in a second
        distance = 0.15f + 0.85f * chance();
        seen = chance() < 0.7f;
        const float angle = chance() * 6.2831853f;
        w.flashX = std::sin(angle), w.flashZ = std::cos(angle);
        w.boltSeed = std::floor(chance() * 900.0f);
        thunderIn = 0.5f + 4.0f * distance;
    }
    const auto pulse = [](float t, float fall) { return t < 0.0f ? 0.0f : t < 0.05f ? t / 0.05f : std::exp(-(t - 0.05f) / fall); };
    const float light = pulse(since, 0.13f) + (second > 0.0f ? 0.75f * pulse(since - second, 0.24f) : 0.0f);
    const float strength = float(s.lightning) / 100.0f * (1.15f - 0.75f * distance);
    w.flash = storm ? (std::min)(light, 1.0f) * strength : 0.0f;
    w.bolt = storm && seen ? (std::min)(pulse(since, 0.10f) + (second > 0.0f ? 0.9f * pulse(since - second, 0.13f) : 0.0f), 1.0f) *
                                 (std::min)(1.0f, float(s.lightning) / 60.0f) : 0.0f;
    if (thunderIn >= 0.0f && (thunderIn -= step) < 0.0f) {
        w.thunderLoudness = 1.1f - 0.8f * distance;
        w.thunderSide = w.flashX.load();
        w.thunders.fetch_add(1);
    }
}

}  // namespace

void applyFrame() {
    noteSky();
    noteShape();
    moveWeather();
}

}  // namespace tz::stage_scene
