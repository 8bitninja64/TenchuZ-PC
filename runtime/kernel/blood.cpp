// Enhanced blood (blood.h). The title's particle effects (DATA/EFFECT/PARTICLE.EFP) live in an array of
// 240 types of 64 slots of 528 bytes at 0x82BDF820. A slot: +0 type (0 = free), +16 position, three
// tracks (value, start, end: 16 bytes each, then age and length in ticks) for color +332 and size +400,
// +500 set until the second half of its life, +516 ticks left. +116..+332 holds the type's parameters,
// and a new particle copies those of slot 0: changing slot 0 changes all blood to come.
// Types 129-136 are the blood of a killing blow (132 and 136 its pool), 137-144 that of a hit.
#include "kernel/blood.h"

#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "host/settings.h"
#include "gpu/d3d11/blood_decals.h"
#include "guest/host.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>
#include <vector>

namespace tz::blood {
namespace {

constexpr uint32_t kSlots = 0x82BDF820, kSlotSize = 528, kSlotCount = 64, kTypeSize = kSlotSize * kSlotCount;
constexpr uint32_t kPosition = 16, kParameters = 116, kColor = 332, kSize = 400, kFirstHalf = 500, kTicksLeft = 516;
constexpr uint32_t kTrackAge = 48, kTrackLength = 52;
constexpr uint32_t kPeakColor = 272;       // parameters: the color at the middle of a particle's life
constexpr uint32_t kForever = 0x40000000;  // ticks

float loadFloat(uint32_t address) {
    const uint32_t bits = load32(address);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}
void storeFloat(uint32_t address, float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    store32(address, bits);
}
uint32_t slotAddress(uint32_t type, uint32_t slot) { return kSlots + type * kTypeSize + slot * kSlotSize; }

// ---- The parameters -------------------------------------------------------------------------

struct Look {
    uint32_t type;
    float count, life, size;
    float red0, red1;  // red at the start and the middle (133-136 take light away: there it is the red
                       // they take, and little of it keeps overlapping layers from turning black)
};
constexpr Look kLooks[] = {
    {129, 1.3f, 1.6f, 1.0f, 0.50f, 0.50f}, {130, 1.3f, 1.6f, 1.0f, 0.75f, 0.75f},
    {131, 1.3f, 1.4f, 1.0f, 0.50f, 0.50f}, {132, 1.0f, 1.0f, 1.25f, 0.40f, 0.37f},
    {133, 1.3f, 1.6f, 1.0f, 0.30f, 0.30f}, {134, 1.3f, 1.6f, 1.0f, 0.25f, 0.25f},
    {135, 1.3f, 1.4f, 1.0f, 0.25f, 0.25f}, {136, 1.0f, 1.0f, 1.25f, 0.03f, 0.10f},
    {137, 0.6f, 1.0f, 0.8f, 0.50f, 0.50f}, {138, 0.6f, 1.0f, 0.8f, 0.40f, 0.40f},
    {139, 0.6f, 1.0f, 0.8f, 0.50f, 0.50f}, {140, 0.6f, 1.0f, 0.8f, 0.55f, 0.55f},
};
// Count, life (least, most) and the lengths that go with it: size, color, texture frame.
constexpr uint32_t kLifeFields[] = {120, 124, 200, 252, 312};
constexpr uint32_t kFieldCount = 1 + std::size(kLifeFields) + 12 + 2;
using Fields = std::array<uint32_t, kFieldCount>;

constexpr uint32_t fieldOffset(uint32_t i) {
    if (i == 0) return 116;
    if (i <= std::size(kLifeFields)) return kLifeFields[i - 1];
    if (i < kFieldCount - 2) return 204 + (i - 1 - uint32_t(std::size(kLifeFields))) * 4;  // four x, y, z sizes
    return i == kFieldCount - 2 ? 256 : 272;
}
Fields readFields(uint32_t type) {
    Fields f;
    for (uint32_t i = 0; i < kFieldCount; ++i) f[i] = load32(slotAddress(type, 0) + fieldOffset(i));
    return f;
}
void writeFields(uint32_t type, const Fields& f) {
    for (uint32_t i = 0; i < kFieldCount; ++i) store32(slotAddress(type, 0) + fieldOffset(i), f[i]);
}
uint32_t scaledFloat(uint32_t bits, float scale) {
    float value;
    std::memcpy(&value, &bits, 4);
    if (std::fabs(value) > 1.0f) value *= scale;  // 1 = the flat axis of a pool
    std::memcpy(&bits, &value, 4);
    return bits;
}
Fields enhance(const Fields& original, const Look& look) {
    Fields f = original;
    f[0] = (std::min)(uint32_t(float(f[0]) * look.count + 0.5f), kSlotCount);
    uint32_t i = 1;
    for (; i <= std::size(kLifeFields); ++i) f[i] = uint32_t(float(f[i]) * look.life + 0.5f);
    for (; i < kFieldCount - 2; ++i) f[i] = scaledFloat(f[i], look.size);
    std::memcpy(&f[i], &look.red0, 4);
    std::memcpy(&f[i + 1], &look.red1, 4);
    return f;
}

struct Written {
    bool on = false;
    Fields original{}, enhanced{};
};
Written g_written[std::size(kLooks)];

void applyLooks(bool on) {
    for (size_t i = 0; i < std::size(kLooks); ++i) {
        Written& w = g_written[i];
        const Fields now = readFields(kLooks[i].type);
        if (w.on && now == w.enhanced) {
            if (on) continue;
            writeFields(kLooks[i].type, w.original);
            w.on = false;
        } else {  // the file's own values: not changed yet, or loaded again
            w.on = false;
            if (!on || now[0] == 0 || now[0] > kSlotCount || now[2] == 0) continue;  // off, or not loaded
            w.original = now;
            w.enhanced = enhance(now, kLooks[i]);
            writeFields(kLooks[i].type, w.enhanced);
            w.on = true;
        }
    }
}

// ---- The pools ------------------------------------------------------------------------------

struct Pool {
    uint32_t type = 0, body = 0;
    float x = 0, y = 0, z = 0;
    bool held = false;                          // spread to its full size, stays
    std::vector<uint32_t> slots;                // empty while parked
    std::vector<std::array<uint8_t, kSlotSize>> parked;
};
std::vector<Pool> g_pools;
constexpr uint32_t kPoolTypes[] = {132, 136};
constexpr size_t kMaxPools = 128;

uint32_t player() { return load32(0x82B58A58); }

template <class F>
void forEachCharacter(F f) {
    const uint32_t count = (std::min)(load32(0x82B58E6C), 64u);
    for (uint32_t i = 0; i < count; ++i)
        if (const uint32_t c = load32(0x82B57930 + i * 4)) f(c);
}
bool dead(uint32_t c) { return loadFloat(c + 0x118C) <= 0.0f; }

float distance2(const Pool& p, uint32_t character) {
    const float dx = loadFloat(character + 0xD80) - p.x, dy = loadFloat(character + 0xD84) - p.y,
                dz = loadFloat(character + 0xD88) - p.z;
    return dx * dx + dy * dy + dz * dz;
}
uint32_t bodyNear(const Pool& p) {
    uint32_t best = 0;
    float bestDistance = 400.0f * 400.0f;
    forEachCharacter([&](uint32_t c) {
        if (const float d = distance2(p, c); dead(c) && d < bestDistance) best = c, bestDistance = d;
    });
    return best;
}
bool bodyThere(const Pool& p) {
    if (!p.body) return true;  // nobody found near it: stays until the stage ends
    bool there = false;
    forEachCharacter([&](uint32_t c) { there |= c == p.body && dead(c); });
    return there;
}

void hold(uint32_t slot) {
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t color = load32(slot + kPeakColor + i * 4), size = load32(slot + kSize + i * 4);
        for (uint32_t k = 0; k < 3; ++k) {
            store32(slot + kColor + k * 16 + i * 4, color);
            store32(slot + kSize + k * 16 + i * 4, size);
        }
    }
    for (const uint32_t track : {kColor, kSize}) {
        store32(slot + track + kTrackAge, 0);
        store32(slot + track + kTrackLength, kForever);
    }
    store32(slot + kTicksLeft, kForever);
}
void fadeOut(uint32_t slot) {
    constexpr uint32_t kTicks = 60;
    storeFloat(slot + kColor + 32 + 12, 0.0f);
    store32(slot + kColor + kTrackAge, 0);
    store32(slot + kColor + kTrackLength, kTicks);
    store32(slot + kFirstHalf, 0);
    store32(slot + kTicksLeft, kTicks);
}

uint32_t freeSlots(uint32_t type, std::vector<uint32_t>* list = nullptr) {
    uint32_t n = 0;
    for (uint32_t s = 0; s < kSlotCount; ++s)
        if (const uint32_t a = slotAddress(type, s); !load32(a)) {
            ++n;
            if (list) list->push_back(a);
        }
    return n;
}
void park(Pool& p) {
    for (const uint32_t a : p.slots) {
        std::memcpy(p.parked.emplace_back().data(), memory->host<uint8_t>(a), kSlotSize);
        store32(a, 0);
    }
    p.slots.clear();
}
void unpark(Pool& p, const std::vector<uint32_t>& room) {
    for (size_t i = 0; i < p.parked.size(); ++i) {
        uint8_t* to = memory->host<uint8_t>(room[i]);
        const uint8_t* from = p.parked[i].data();
        std::memcpy(to, from, kParameters);
        // Slot 0 keeps its parameters: new blood is made from them.
        if (room[i] != slotAddress(p.type, 0)) std::memcpy(to + kParameters, from + kParameters, kColor - kParameters);
        std::memcpy(to + kColor, from + kColor, kSlotSize - kColor);
        p.slots.push_back(room[i]);
    }
    p.parked.clear();
}

void findNewPools(uint32_t type) {
    for (uint32_t s = 0; s < kSlotCount; ++s) {
        const uint32_t a = slotAddress(type, s);
        if (load32(a) != type) continue;
        bool known = false;
        for (const Pool& p : g_pools) known |= std::find(p.slots.begin(), p.slots.end(), a) != p.slots.end();
        // Its second half (the original's fade): a pool from before the setting was turned on, or let go.
        if (known || !load32(a + kFirstHalf)) continue;
        const float x = loadFloat(a + kPosition), y = loadFloat(a + kPosition + 4), z = loadFloat(a + kPosition + 8);
        auto same = std::find_if(g_pools.begin(), g_pools.end(), [&](const Pool& p) {
            return p.type == type && !p.held && !p.slots.empty() && p.x == x && p.y == y && p.z == z;
        });
        if (same == g_pools.end()) {
            if (g_pools.size() >= kMaxPools) return;
            Pool p;
            p.type = type, p.x = x, p.y = y, p.z = z;
            p.body = bodyNear(p);
            same = g_pools.insert(g_pools.end(), std::move(p));
        }
        same->slots.push_back(a);
    }
}

// A type has room for 64 particles, a pool takes 4 or 6: the pools nearest to the player are shown, the
// others parked here, and room for two new ones is kept free.
void makeRoom(uint32_t type, uint32_t who) {
    const uint32_t perPool = (std::max)(load32(slotAddress(type, 0) + 116), 1u);
    Pool *farthest = nullptr, *nearest = nullptr;
    float far2 = 0, near2 = 0;
    for (Pool& p : g_pools) {
        if (p.type != type || !p.held) continue;
        const float d = distance2(p, who);
        if (!p.slots.empty() && (!farthest || d > far2)) farthest = &p, far2 = d;
        if (p.slots.empty() && (!nearest || d < near2)) nearest = &p, near2 = d;
    }
    std::vector<uint32_t> room;
    const uint32_t free = freeSlots(type, &room);
    if (farthest && free < perPool * 2) {
        park(*farthest);
    } else if (nearest && free >= perPool * 2 + nearest->parked.size()) {
        unpark(*nearest, room);
    } else if (nearest && farthest && std::sqrt(near2) + 200.0f < std::sqrt(far2)) {
        park(*farthest);  // its place goes to the nearer one in the next frame
    }
}

void applyPools(bool on) {
    const uint32_t who = player();
    for (size_t i = 0; i < g_pools.size();) {
        Pool& p = g_pools[i];
        // Slots the title took back (a new stage clears them), or gave to another particle.
        std::erase_if(p.slots, [&](uint32_t a) { return load32(a) != p.type || loadFloat(a + kPosition) != p.x; });
        const bool gone = p.slots.empty() && p.parked.empty();
        const bool stageOver = !who || !bodyThere(p);
        if (!gone && !stageOver && on) {
            ++i;
            continue;
        }
        for (const uint32_t a : p.slots)
            if (stageOver) store32(a, 0);
            else if (p.held) fadeOut(a);
        g_pools.erase(g_pools.begin() + ptrdiff_t(i));
    }
    if (!on || !who) return;
    for (const uint32_t type : kPoolTypes) findNewPools(type);
    for (Pool& p : g_pools) {
        if (p.held || p.slots.empty()) continue;
        if (!p.body) p.body = bodyNear(p);
        // Two ticks a frame at 30 fps, more in a slow frame: hold it just before it would start to fade.
        const uint32_t a = p.slots.front();
        if (load32(a + kFirstHalf) && int32_t(load32(a + kTicksLeft)) > 16) continue;
        for (const uint32_t slot : p.slots) hold(slot);
        p.held = true;
    }
    for (const uint32_t type : kPoolTypes) makeRoom(type, who);
}

}  // namespace

void applyFrame() {
    const bool on = host::settings().enhancedBlood;
    applyLooks(on);
    applyPools(on);
    applySplatter();
    std::vector<std::array<float, 3>> centers;  // for the renderer, which lays them on what the picture shows
    for (const Pool& p : g_pools) centers.push_back({p.x, p.y, p.z});
    addSplatCenters(centers);
    gpu::BloodDecals::publish(std::move(centers));
}

}  // namespace tz::blood
