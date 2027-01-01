#include "kernel/light_scene.h"

#include "gpu/light_scene.h"
#include "gpu/stage_models.h"
#include "host/settings.h"
#include "host/weather.h"
#include "kernel/blood_parts.h"

#include <algorithm>
#include <cmath>

namespace tz::light_scene {
namespace {

using namespace blood;

// The stage's light volumes, 80 bytes each: +0 type, +8 angle, +48 middle of its floor, +64 size. Types 1 and 6
// are lit places (0 are dark ones, for hiding): a lantern hangs in the middle of each.
constexpr uint32_t kVolumeCount = 0x833B1DD8, kVolumes = 0x833B1DDC;
constexpr float kLanternHeight = 149.0f;
// The live effects (blood.cpp): 64 slots of 528 bytes for each type, +0 the type while in use, +16 the place.
constexpr uint32_t kEffects = 0x82BDF820;

struct Flame {
    uint32_t type;
    float strength, reach, above, color[3];
};
constexpr Flame kFlames[] = {
    {1, 2.0f, 520.0f, 4.0f, {1.15f, 0.78f, 0.45f}},     // candles
    {2, 2.0f, 520.0f, 4.0f, {1.15f, 0.78f, 0.45f}},
    {3, 4.0f, 950.0f, 12.0f, {1.25f, 0.76f, 0.38f}},    // torches
    {5, 4.0f, 950.0f, 12.0f, {1.25f, 0.76f, 0.38f}},
    {8, 4.0f, 950.0f, 12.0f, {1.25f, 0.76f, 0.38f}},
    {57, 3.2f, 900.0f, 42.0f, {1.25f, 0.76f, 0.38f}},   // hearths
    {157, 3.5f, 800.0f, 0.0f, {1.25f, 0.72f, 0.34f}},   // someone burns
    {167, 2.6f, 650.0f, 0.0f, {1.15f, 0.80f, 0.50f}},   // a paper lantern
    {177, 2.5f, 600.0f, 0.0f, {1.25f, 0.72f, 0.34f}},   // a burning arrow
    {188, 9.0f, 1500.0f, 20.0f, {1.30f, 0.70f, 0.36f}}, // an explosion
    {221, 4.5f, 900.0f, 0.0f, {1.25f, 0.72f, 0.34f}},   // breathed fire
};

float length2(Vec v) { return dot(v, v); }

void gatherLamps(std::vector<gpu::Lamp>& lamps, Vec middle) {
    std::vector<Vec> flames;
    const auto add = [&](Vec at, float strength, float reach, const float (&color)[3], float flicker, float frame) {
        // A flame is never still, a stage full of them not in step.
        const float t = host::weather::g_state.seconds, own = at.x * 0.013f + at.z * 0.021f;
        const float glow = strength * (1.0f + flicker * (0.5f * std::sin(t * 11.3f + own) + 0.3f * std::sin(t * 17.9f + 2.0f * own) + 0.2f * std::sin(t * 5.1f + 3.0f * own)));
        gpu::Lamp lamp;
        lamp.at[0] = at.x, lamp.at[1] = at.y, lamp.at[2] = at.z, lamp.reach = reach, lamp.frame = frame;
        for (int i = 0; i < 3; ++i) lamp.color[i] = color[i] * glow;
        lamps.push_back(lamp);
    };
    for (const Flame& flame : kFlames) {
        struct Spot { Vec sum; int count; };
        std::vector<Spot> spots;  // a fire is many particles
        for (uint32_t slot = 0; slot < 64; ++slot) {
            const uint32_t address = kEffects + (flame.type * 64 + slot) * 528;
            if (load32(address) != flame.type) continue;
            const Vec at = readVec(address + 16);
            if (!(length2(at - middle) < 5000.0f * 5000.0f)) continue;
            bool known = false;
            for (Spot& s : spots)
                if (length2(s.sum * (1.0f / float(s.count)) - at) < 60.0f * 60.0f) {
                    s.sum = s.sum + at, ++s.count, known = true;
                    break;
                }
            if (!known) spots.push_back({at, 1});
        }
        for (const Spot& s : spots) {
            const Vec at = s.sum * (1.0f / float(s.count)) + Vec{0, flame.above, 0};
            flames.push_back(at);
            add(at, flame.strength, flame.reach, flame.color, 0.07f, 32.0f);
        }
    }
    const uint32_t count = load32(kVolumeCount), list = load32(kVolumes);
    if (count <= 1024 && list >= 0x40000000 && list < 0x70000000 && !(list & 3))
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t volume = list + i * 80, type = load32(volume);
            if (type != 1 && type != 6) continue;
            const Vec at = readVec(volume + 48) + Vec{0, kLanternHeight, 0}, size = readVec(volume + 64);
            if (!(length2(at - middle) < 5000.0f * 5000.0f) || !(size.x > 10.0f)) continue;
            // A flame in it is the lamp itself.
            if (std::any_of(flames.begin(), flames.end(), [&](Vec f) {
                    return std::fabs(f.x - at.x) < 0.5f * size.x && std::fabs(f.z - at.z) < 0.5f * size.z && std::fabs(f.y - at.y) < 250.0f;
                })) continue;
            const float color[3] = {1.15f, 0.80f, 0.50f};
            add(at, 3.6f, (std::max)(size.x, size.z) * 1.1f + 400.0f, color, 0.03f, 80.0f);
        }
    std::sort(lamps.begin(), lamps.end(), [&](const gpu::Lamp& a, const gpu::Lamp& b) {
        return length2(Vec{a.at[0], a.at[1], a.at[2]} - middle) < length2(Vec{b.at[0], b.at[1], b.at[2]} - middle);
    });
    if (lamps.size() > 24) lamps.resize(24);
}

// Bones of every human: legs 2-4 (right, ankle to hip) and 5-7, arms 8-10 and 12, 13 (right) and 16, 17, 19, 21,
// the back 24-26, the head 22, 23.
bool bodyOf(uint32_t who, gpu::Body& body) {
    Vec at[28];
    Vec toes[2];
    const Vec feet = readVec(who + 0xD80);
    for (const uint32_t b : {2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 13u, 16u, 17u, 19u, 21u, 22u, 23u, 25u}) {
        const Bone bone = boneOf(who, b);
        at[b] = bone.at;
        if (!(length2(bone.at - feet) < 400.0f * 400.0f)) return false;  // another build, an animal
        if (b == 2 || b == 5) toes[b == 5] = bone.at - bone.z * 17.0f - Vec{0, 5, 0};
    }
    const Vec chest = (at[13] + at[21]) * 0.5f, neck = at[22] - at[23];
    const float l = std::sqrt((std::max)(length2(neck), 1e-4f));
    const Vec crown = at[22] + neck * (11.0f / l);
    int n = 0;
    const auto limb = [&](Vec a, float ra, Vec b, float rb) {
        gpu::Limb& limb = body.limbs[size_t(n++)];
        limb = {{a.x, a.y, a.z}, ra, {b.x, b.y, b.z}, rb};
    };
    limb(at[4], 10, at[3], 7), limb(at[3], 7, at[2], 4.5f), limb(at[2], 4.5f, toes[0], 3.5f);
    limb(at[7], 10, at[6], 7), limb(at[6], 7, at[5], 4.5f), limb(at[5], 4.5f, toes[1], 3.5f);
    limb(at[25], 14, chest, 14);
    limb(at[22], 9, crown, 10);
    limb(at[13], 7, at[8], 6), limb(at[8], 6, at[9], 5), limb(at[9], 5, at[10], 4);
    limb(at[21], 7, at[19], 6), limb(at[19], 6, at[16], 5), limb(at[16], 5, at[17], 4);
    const Vec middle = (at[25] + chest) * 0.5f;
    float reach = 0.0f;
    for (const gpu::Limb& l2 : body.limbs)
        reach = (std::max)({reach, std::sqrt(length2(Vec{l2.from[0], l2.from[1], l2.from[2]} - middle)) + l2.fromRadius,
                            std::sqrt(length2(Vec{l2.to[0], l2.to[1], l2.to[2]} - middle)) + l2.toRadius});
    body.middle[0] = middle.x, body.middle[1] = middle.y, body.middle[2] = middle.z, body.radius = reach;
    return true;
}

}  // namespace

void applyFrame(uint64_t frame) {
    if (!host::settings().realTimeLight || !host::weather::g_state.stage) return;
    gpu::LightScene scene;
    scene.frame = frame;
    for (int i = 0; i < 3; ++i) scene.mainLight[i] = gpu::g_stageSky.light[i];
    if (const uint32_t who = load32(0x82B58A58)) {
        const Vec middle = readVec(who + 0xD80);
        gatherLamps(scene.lamps, middle);
        // The player, then who is near.
        std::vector<std::pair<float, uint32_t>> near_{{0.0f, who}};
        const uint32_t count = (std::min)(load32(0x82B58E6C), 64u);
        for (uint32_t i = 0; i < count; ++i)
            if (const uint32_t c = load32(0x82B57930 + i * 4); c && c != who) {
                const float away = length2(readVec(c + 0xD80) - middle);
                if (away < 2200.0f * 2200.0f) near_.push_back({away, c});
            }
        std::sort(near_.begin() + 1, near_.end());
        for (const auto& [away, c] : near_) {
            gpu::Body body;
            if (scene.bodies.size() < 10 && bodyOf(c, body)) scene.bodies.push_back(body);
        }
    }
    if (traceEnabled("raylight") && frame % 300 == 0) logf("[light] %zu lamps, %zu bodies", scene.lamps.size(), scene.bodies.size());
    gpu::LightScenes::publish(std::move(scene));
}

}  // namespace tz::light_scene
