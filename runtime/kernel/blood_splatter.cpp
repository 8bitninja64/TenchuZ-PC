// Blood splatter on walls and the ground ([extras] blood_splatter, blood.h). The title only lays a pool
// of blood under a body. Here every killing blow and hit sends a few rays from the wound to the walls and
// down to the ground around (the title's own ray test, sub_823DC650) and leaves a splat where they land. The splats live in host memory. Once the
// title has drawn its effects, drawSplatter() lends one of its effect types, the darkening layer of a pool
// (136), one wall's (or the ground's) splats at a time with its direction, lets the title draw it
// (sub_82389690), and puts the type back as it was. See blood.cpp for the layout of an effect slot.
#include "kernel/blood.h"
#include "kernel/blood_parts.h"

#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "host/settings.h"
#include "guest/host.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace tz::blood {
namespace {

constexpr uint32_t kSlots = 0x82BDF820, kSlotSize = 528, kSlotCount = 64, kTypeSize = kSlotSize * kSlotCount;
constexpr uint32_t kDirections = 0x82BDE4E0;  // a vector per type: which way a flat effect faces
constexpr uint32_t kKill = 132, kHit = 137, kLayer = 136;
constexpr uint32_t kForever = 0x40000000;
constexpr size_t kMaxSplats = 768;
constexpr float kOffWall = 2.5f, kSeen = 5000.0f, kPi = 3.14159265f;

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
Vec loadVec(uint32_t address) { return {loadFloat(address), loadFloat(address + 4), loadFloat(address + 8)}; }
uint32_t slotAddress(uint32_t type, uint32_t slot) { return kSlots + type * kTypeSize + slot * kSlotSize; }

}  // namespace

float random(float least, float most) {  // the title's own generator is left alone
    static uint32_t state = 0x2545F491;
    state ^= state << 13, state ^= state >> 17, state ^= state << 5;
    return least + (most - least) * float(state >> 8) / 16777215.0f;
}

namespace {

struct Splat {
    Vec at, normal;
    float width = 0, height = 0, alpha = 0;
    uint32_t frame = 0;  // of the pool's six pictures
    uint32_t body = 0;   // the dead character it belongs to; 0: stays until the stage ends
    float age = 0;       // ms; below 0 the blood is still flying
    bool ground = false, turned = false;  // turned: the picture half a turn round
    float foot = 0;      // a footprint: 1 right, -1 left (the renderer draws its shape)
    Vec heading;         // of a footprint: where the toes point
    bool flung = false;  // from the sword (blood_sword.cpp), not from a wound
};
std::vector<Splat> g_splats;
std::array<bool, kSlotCount> g_live[2];  // the slots of kKill and kHit that were in use in the last frame

// ---- Finding walls and ground ----------------------------------------------------------------------

// Kinds of surface (result + 112) a ray passes through: ones characters walk through and nobody sees, such as
// a sheet 15 units over the floor of mission 1's kitchen.
constexpr uint32_t kUnseen = 4;

}  // namespace

bool castRay(Vec from, Vec to, Wall& wall) {
    // Room for the result in the part of the stack callGuest leaves free.
    const uint32_t result = (currentContext().r1.u32 - 0x1E0) & ~15u;
    std::memset(memory->host<uint8_t>(result), 0, 0x120);
    const float vectors[2][4] = {{from.x, from.y, from.z, 1.0f}, {to.x, to.y, to.z, 1.0f}};
    if (!(callGuest(0x823DC650, {result, 0, 1, kUnseen}, vectors, 2) & 0xFF)) return false;
    wall.at = loadVec(result);
    wall.normal = loadVec(result + 96);
    wall.fixed = load32(result + 36) < 0x10000000;  // a triangle of the stage; things that move have a high bit
    const float length = std::sqrt(dot(wall.normal, wall.normal));
    if (!(length > 0.5f && length < 2.0f)) return false;
    wall.normal = wall.normal * (1.0f / length);
    if (dot(wall.normal, to - from) > 0.0f) wall.normal = wall.normal * -1.0f;
    return true;
}

namespace {

bool isGround(Vec normal) { return normal.y > 0.75f; }
// The two directions a splat's width and height lie in.
void axes(Vec normal, Vec& side, Vec& up) {
    side = isGround(normal) ? Vec{normal.y, -normal.x, 0.0f} : Vec{normal.z, 0.0f, -normal.x};
    side = side * (1.0f / std::sqrt(dot(side, side)));
    up = cross(normal, side);
}
// Is there wall behind the whole splat, or does it reach past an edge? On the ground half of it is
// enough: the renderer leaves out what has nothing under it (gpu/d3d11/blood_decals.h).
bool fits(const Wall& wall, float width, float height) {
    Vec side, up;
    axes(wall.normal, side, up);
    if (isGround(wall.normal)) {
        int found = 0;
        for (int i = 0; i < 4 && found < 2; ++i) {
            const Vec corner = wall.at + side * (width * (i & 1 ? 0.38f : -0.38f)) + up * (height * (i & 2 ? 0.38f : -0.38f));
            Wall there;
            found += castRay(corner + wall.normal * 20.0f, corner - wall.normal * 20.0f, there) && there.fixed && isGround(there.normal);
        }
        return found == 2;
    }
    for (int i = 0; i < 4; ++i) {
        const Vec corner = wall.at + side * (width * (i & 1 ? 0.38f : -0.38f)) + up * (height * (i & 2 ? 0.38f : -0.38f));
        Wall there;
        if (!castRay(corner + wall.normal * 8.0f, corner - wall.normal * 8.0f, there) || !there.fixed ||
            dot(there.normal, wall.normal) < 0.97f)
            return false;
    }
    return true;
}

struct Spray {
    float angle, range;  // degrees from the blow's direction
};
constexpr Spray kKillSpray[] = {{0, 340},   {-18, 340}, {18, 340},  {-40, 300},  {40, 300}, {-65, 240},
                                {65, 240},  {-95, 160}, {95, 160},  {-135, 130}, {135, 130}};
constexpr Spray kHitSpray[] = {{0, 220}, {-28, 200}, {28, 200}};
// On the ground: how far from the wound it lands. Past the pool, and most of it the way the blow went.
constexpr Spray kKillDrops[] = {{0, 190},   {-14, 270}, {12, 340},  {-38, 170}, {36, 220},  {-70, 150},
                                {64, 180},  {-110, 130}, {105, 140}, {160, 120}, {-150, 125},
                                {-5, 120},  {22, 130},  {-26, 330}, {30, 400},  {50, 300}, {-55, 260}, {4, 420}};
constexpr Spray kHitDrops[] = {{0, 95}, {-22, 150}, {26, 60}, {12, 190}, {-40, 80}, {45, 130}};

void addSplat(const Wall& wall, float width, float height, float flight, uint32_t body) {
    if (g_splats.size() >= kMaxSplats) g_splats.erase(g_splats.begin());
    Splat splat;
    // Overlapping splats a hair apart.
    splat.at = wall.at + wall.normal * (kOffWall + 0.1f * float(g_splats.size() % 8)), splat.normal = wall.normal;
    splat.width = width, splat.height = height, splat.alpha = random(0.55f, 0.8f);
    splat.frame = uint32_t(random(0.0f, 5.99f)), splat.body = body;
    splat.age = -flight;
    splat.ground = isGround(wall.normal), splat.turned = splat.ground && random(0.0f, 1.0f) < 0.5f;
    g_splats.push_back(splat);
}

// A splat where a ray landed, smaller if there is no room, with drops around it.
bool land(const Wall& wall, float size, float tall, int drops, float flight, uint32_t body) {
    bool room = false;
    for (int attempt = 0; attempt < 3 && !(room = fits(wall, size, size * tall)); ++attempt) size *= 0.65f;
    TZ_TRACE("blood", "[blood]   %s, size %.0f", room ? "splat" : "no room", size);
    if (!room) return false;
    addSplat(wall, size, size * tall, flight, body);
    Vec side, up;
    axes(wall.normal, side, up);
    // All around on the ground; on a wall more of them above and beside than below.
    const bool ground = isGround(wall.normal);
    const float least = ground ? 0.0f : -0.5f, most = ground ? 2.0f * kPi : kPi + 0.5f;
    for (; drops > 0; --drops) {
        const float around = random(least, most), away = size * random(0.55f, ground ? 1.4f : 1.0f);
        const float small = size * random(0.2f, 0.45f);
        Wall drop = wall;
        drop.at = wall.at + side * (std::cos(around) * away) + up * (std::sin(around) * away);
        if (fits(drop, small, small)) addSplat(drop, small, small * random(0.9f, 1.5f), flight + random(0.0f, 90.0f), body);
    }
    return true;
}

void trace(const char* what, float angle, bool hit, const Wall& wall) {
    TZ_TRACE("blood", "[blood] %s ray %.0f deg: %s %.0f %.0f %.0f normal %.2f %.2f %.2f", what, angle,
             !hit ? "nothing" : wall.fixed ? "stage" : "moving thing", wall.at.x, wall.at.y, wall.at.z, wall.normal.x,
             wall.normal.y, wall.normal.z);
}

template <size_t N>
void splashWalls(Vec from, float direction, const Spray (&spray)[N], size_t most, float least, float largest, float delay,
                 uint32_t body) {
    size_t made = 0;
    for (const Spray& s : spray) {
        if (made == most) return;
        const float angle = direction + (s.angle + random(-7.0f, 7.0f)) * kPi / 180.0f;
        const float rise = random(-0.22f, 0.30f);
        Wall wall;
        const bool hit = castRay(from, from + Vec{std::sin(angle), rise, std::cos(angle)} * s.range, wall);
        trace("wall", s.angle, hit, wall);
        if (!hit || !wall.fixed || wall.normal.y < -0.1f || wall.normal.y > 0.35f) continue;
        const Vec way = wall.at - from;
        const float distance = std::sqrt(dot(way, way));
        const float size = random(least, largest) * (1.0f - 0.4f * distance / s.range);
        made += land(wall, size, random(0.85f, 1.45f), int(random(1.0f, 3.99f)), delay + distance * 0.6f, body);
    }
}

// `height`: of the wound above the ground.
template <size_t N>
void splashGround(Vec from, float height, float direction, const Spray (&drops)[N], size_t most, float least, float largest,
                  float delay, uint32_t body) {
    size_t made = 0;
    for (const Spray& s : drops) {
        if (made == most) return;
        const float angle = direction + (s.angle + random(-10.0f, 10.0f)) * kPi / 180.0f, away = s.range * random(0.85f, 1.2f);
        Wall ground;
        // A little further than the ground is, for a step or a slope down; a wall in between stops it.
        const Vec way{std::sin(angle) * away, -height, std::cos(angle) * away};
        const bool hit = castRay(from, from + way * 1.4f, ground);
        trace("ground", s.angle, hit, ground);
        if (!hit || !ground.fixed || !isGround(ground.normal)) continue;
        // The further it flies, the smaller it is.
        const float size = random(least, largest) * (1.15f - 0.45f * (std::min)(away / 340.0f, 1.0f));
        made += land(ground, size, random(0.8f, 1.25f), int(random(1.0f, 3.99f)), delay + away * 0.8f, body);
    }
}

// A kill's walls and ground are found in two frames: together they can take 5 ms.
struct GroundNext {
    Vec from;
    float direction;
    uint32_t body;
    bool again;
};
std::vector<GroundNext> g_groundNext;

template <class F>
void forEachCharacter(F f) {
    const uint32_t count = (std::min)(load32(0x82B58E6C), 64u);
    for (uint32_t i = 0; i < count; ++i)
        if (const uint32_t c = load32(0x82B57930 + i * 4)) f(c);
}
bool dead(uint32_t c) { return loadFloat(c + 0x118C) <= 0.0f; }

void watch(uint32_t type, std::array<bool, kSlotCount>& live, uint32_t who) {
    bool found = false;
    Vec wound;
    for (uint32_t s = 0; s < kSlotCount; ++s) {
        const uint32_t slot = slotAddress(type, s);
        const bool now = load32(slot) == type;
        // A pool blood.cpp holds or brings back has kForever left: not a new one.
        if (now && !live[s] && !found && load32(slot + 516) < 0x10000) found = true, wound = loadVec(slot + 16);
        live[s] = now;
    }
    if (found && type == kKill) swordStruck(wound);
    if (!found || !host::settings().bloodSplatter) return;
    const Vec player = loadVec(who + 0xD80);
    const float direction = std::atan2(wound.x - player.x, wound.z - player.z);
    const auto start = std::chrono::steady_clock::now();
    if (type == kKill) {
        uint32_t body = 0;
        float nearest = 400.0f;
        forEachCharacter([&](uint32_t c) {
            const Vec way = loadVec(c + 0xD80) - wound;
            if (const float d = std::sqrt(dot(way, way)); dead(c) && d < nearest) body = c, nearest = d;
        });
        // The title asks for a kill's pool twice, some frames apart: less the second time.
        const bool again = body && std::any_of(g_splats.begin(), g_splats.end(), [&](const Splat& s) { return s.body == body; });
        const Vec from = wound + Vec{0, 105, 0};
        splashWalls(from, direction, kKillSpray, again ? 2 : 5, 60, again ? 90 : 125, 180, body);
        g_groundNext.push_back({from, direction, body, again});
    } else {
        splashWalls(wound, direction, kHitSpray, 2, 32, 56, 40, 0);
        splashGround(wound, 130, direction, kHitDrops, 4, 22, 48, 40, 0);
    }
    TZ_TRACE("blood", "[blood] %s: %zu splats now, found in %.2f ms", type == kKill ? "kill" : "hit", g_splats.size(),
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
}

// ---- Footprints -----------------------------------------------------------------------------

// The player's feet get bloody where they stand in a pool or a splat, and leave prints for some steps.
constexpr uint32_t kAnkles[2] = {5, 2};  // bones: left, right
constexpr float kPrintSquare = 32.0f, kAnkleToMiddle = 8.0f, kPrintsPerFoot = 7.0f, kDryAfter = 25000.0f;
constexpr float kPrintFades = 12000.0f, kPrintGone = 20000.0f;  // ms
struct Foot {
    Vec last, stood, heading, print;  // print: where the last one is
    float rest = 0, wet = 0;
    bool known = false, standing = false;
};
std::array<Foot, 2> g_feet;
std::vector<Splat> g_prints;
float g_sinceFeet = 0;

float fade(const Splat& s) {
    return s.foot ? std::clamp((kPrintGone - s.age) / (kPrintGone - kPrintFades), 0.0f, 1.0f) : (std::min)(s.age / 130.0f, 1.0f);
}
bool inBlood(Vec at) {
    auto within = [&](Vec middle, float radius) {
        const Vec way = middle - at;
        return std::fabs(way.y) < 15.0f && way.x * way.x + way.z * way.z < radius * radius;
    };
    for (const Splat& s : g_splats)
        if (s.ground && s.age > 0.0f && within(s.at, 0.32f * (std::min)(s.width, s.height))) return true;
    for (uint32_t s = 0; s < kSlotCount; ++s)
        if (const uint32_t slot = slotAddress(kKill, s); load32(slot) == kKill && loadFloat(slot + 332 + 12) > 0.15f &&
                                                         within(loadVec(slot + 32), 0.32f * std::fabs(loadFloat(slot + 400))))
            return true;
    return false;
}
// A bone's place and the way its -z axis points.
Vec bone(uint32_t who, uint32_t index, Vec& heading) {
    const Bone found = boneOf(who, index);
    heading = found.z * -1.0f, heading.y = 0;
    return found.at;
}
void leavePrint(Foot& foot, float side) {
    const Vec moved = foot.stood - foot.print;
    const float length = std::sqrt(dot(foot.heading, foot.heading));
    if (dot(moved, moved) < 20.0f * 20.0f || length < 0.3f) return;
    Wall ground;
    if (!castRay(foot.stood + Vec{0, 10, 0}, foot.stood - Vec{0, 26, 0}, ground) || !ground.fixed || !isGround(ground.normal)) return;
    if (inBlood(ground.at)) {
        foot.wet = 1.0f;
        return;
    }
    Splat print;
    print.foot = side, print.heading = foot.heading * (1.0f / length);
    print.normal = ground.normal, print.at = ground.at + ground.normal * kOffWall + print.heading * kAnkleToMiddle;
    print.at.y -= dot(print.heading, ground.normal) * kAnkleToMiddle / ground.normal.y;  // along the slope
    print.width = print.height = kPrintSquare, print.alpha = 0.85f * foot.wet, print.ground = true;
    print.age = 1.0f;
    g_prints.push_back(print);
    foot.print = foot.stood, foot.wet -= 1.0f / kPrintsPerFoot;
    TZ_TRACE("blood", "[blood] %s footprint at %.0f %.0f %.0f, blood left %.2f", side > 0 ? "right" : "left", print.at.x,
             print.at.y, print.at.z, foot.wet);
}
void walk(uint32_t who, float ms) {
    for (Splat& s : g_prints) s.age += ms;
    std::erase_if(g_prints, [](const Splat& s) { return s.age >= kPrintGone; });
    // Speeds need a little time between two looks: at a high frame rate, not every frame.
    if ((g_sinceFeet += ms) < 15.0f) return;
    const float seconds = std::exchange(g_sinceFeet, 0.0f) / 1000.0f;
    for (int i = 0; i < 2; ++i) {
        Foot& foot = g_feet[i];
        Vec heading;
        const Vec at = bone(who, kAnkles[i], heading), step = at - foot.last;
        const float speed = std::sqrt(dot(step, step)) / seconds;
        // The best moment for a print: still, and with the heel down.
        const float rest = speed + 10.0f * (at.y - loadFloat(who + 0xD84));
        foot.last = at;
        foot.wet = (std::max)(foot.wet - seconds * 1000.0f / kDryAfter, 0.0f);
        if (!std::exchange(foot.known, true)) continue;
        // On the ground a foot is all but still; swinging forward it does 400 to 1700 units a second. The
        // print shows once the foot has left the place.
        if (foot.standing) {
            const Vec away = at - foot.stood;
            if (rest < foot.rest) foot.rest = rest, foot.stood = at, foot.heading = heading;
            else if (dot(away, away) > 10.0f * 10.0f) {
                foot.standing = false;
                if (foot.wet > 0.05f) leavePrint(foot, i ? 1.0f : -1.0f);
            }
        } else if (speed < 140.0f) {
            foot.standing = true, foot.rest = rest, foot.stood = at, foot.heading = heading;
        }
        // The ankle is 9 units above the sole. Running, a foot rarely lands in the blood itself: low over it will do.
        if (at.y - loadFloat(who + 0xD84) < 20.0f && foot.wet < 0.95f && inBlood(at - Vec{0, 9, 0})) foot.wet = 1.0f;
    }
}

// ---- Drawing --------------------------------------------------------------------------------

float grown(const Splat& s) { return s.foot ? 1.0f : 0.55f + 0.45f * (std::min)((std::max)(s.age, 0.0f) / 130.0f, 1.0f); }
// Blood on a wall runs down it for a while: how much longer the splat has become.
float ranDown(const Splat& s) {
    const float run = s.ground ? 0.0f : (std::min)((std::max)(s.age, 0.0f) / 5000.0f, 1.0f);
    return s.height * grown(s) * 0.22f * run * (2.0f - run);
}

void writeSlot(uint32_t slot, const uint8_t* parameters, const Splat& s) {
    std::memset(memory->host<uint8_t>(slot), 0, kSlotSize);
    std::memcpy(memory->host<uint8_t>(slot + 116), parameters, 216);
    const float width = s.width * grown(s), height = s.height * grown(s) + ranDown(s);
    store32(slot, kLayer);
    store32(slot + 4, kForever);
    for (const uint32_t position : {16u, 32u}) {  // where it started, where it is drawn
        storeFloat(slot + position, s.at.x);
        storeFloat(slot + position + 4, s.at.y - ranDown(s) * 0.5f);
        storeFloat(slot + position + 8, s.at.z);
        storeFloat(slot + position + 12, 1.0f);
    }
    const float color[4] = {0.10f, 1.0f, 1.0f, s.alpha * fade(s)}, turn = s.turned ? -1.0f : 1.0f;
    const float size[4] = {width * turn, 0.0f, height * turn, 0.0f};
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t i = 0; i < 4; ++i) {
            storeFloat(slot + 332 + k * 16 + i * 4, color[i]);
            storeFloat(slot + 400 + k * 16 + i * 4, size[i]);
        }
    store32(slot + 332 + 52, kForever);
    store32(slot + 400 + 52, kForever);
    // The picture: frame, its place now, time a frame, frames, the first one's place and size, columns.
    store32(slot + 468, s.frame);
    store16(slot + 472, uint16_t(s.frame * 64)), store16(slot + 474, 448);
    store32(slot + 476, kForever), store32(slot + 480, 6);
    store16(slot + 484, 0), store16(slot + 486, 448), store16(slot + 488, 64), store16(slot + 490, 64);
    store16(slot + 492, 6);
    store32(slot + 500, 1);
    store32(slot + 516, kForever);
}

// The title turns a type's flat square by atan2(z, y) about x after -atan2(x, y) about z: the vector
// that makes it face along the normal.
void storeDirection(Vec n) {
    if (std::fabs(n.z) < 0.001f) n.z = 0.001f;  // the square's height stays upright on every wall
    n.y = (std::max)(n.y, 0.0001f);
    const float rest = std::sqrt(n.y * n.y + n.z * n.z), limit = 10000.0f;
    const uint32_t to = kDirections + kLayer * 16;
    storeFloat(to, std::clamp(n.x / rest, -limit, limit));
    storeFloat(to + 4, 1.0f);
    storeFloat(to + 8, std::clamp(n.z / n.y, -limit, limit));
    storeFloat(to + 12, 0.0f);
}

}  // namespace

// Virtual function 45 of a character: (result, this, bone).
Bone boneOf(uint32_t who, uint32_t index) {
    const uint32_t matrix = (currentContext().r1.u32 - 0x1E0) & ~15u;
    std::memset(memory->host<uint8_t>(matrix), 0, 64);
    callGuest(load32(load32(who) + 180), {matrix, who, index});
    return {loadVec(matrix), loadVec(matrix + 16), loadVec(matrix + 32), loadVec(matrix + 48)};
}

void addDrop(const Wall& wall, float size, float flight) {
    addSplat(wall, size, size * random(0.8f, 1.3f), flight, 0);
    g_splats.back().flung = true;
}

void applySplatter() {
    const uint32_t who = load32(0x82B58A58);
    if (!who) g_splats.clear();
    if (!who || !host::settings().bloodSplatter) g_groundNext.clear();
    std::erase_if(g_splats, [](const Splat& s) { return !(s.flung ? host::settings().bloodySword : host::settings().bloodSplatter); });
    const bool prints = who && load32(0x82B58E6C) && host::settings().bloodyFootprints;
    if (!prints) g_prints.clear(), g_feet = {};
    if (!who) {
        for (auto& live : g_live) live.fill(false);
        applySword(0, 0.0f);
        return;
    }
    const float ms = std::clamp(loadFloat(0x82B57824), 0.0f, 100.0f);
    for (Splat& s : g_splats) s.age += ms;
    if (!g_splats.empty()) {
        std::vector<uint32_t> bodies;
        forEachCharacter([&](uint32_t c) { if (dead(c)) bodies.push_back(c); });
        const bool stageGone = load32(0x82B58E6C) == 0;
        std::erase_if(g_splats, [&](const Splat& s) {
            return stageGone || (s.body && std::find(bodies.begin(), bodies.end(), s.body) == bodies.end());
        });
    }
    for (const GroundNext& g : std::exchange(g_groundNext, {})) {
        const auto start = std::chrono::steady_clock::now();
        splashGround(g.from, 105, g.direction, kKillDrops, g.again ? 5 : 15, 36, g.again ? 70 : 110, 165, g.body);
        TZ_TRACE("blood", "[blood] ground: %zu splats now, found in %.2f ms", g_splats.size(),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    watch(kKill, g_live[0], who);
    watch(kHit, g_live[1], who);
    applySword(load32(0x82B58E6C) ? who : 0, ms);
    if (prints) walk(who, ms);
}

void addSplatCenters(std::vector<gpu::BloodPlace>& places) {
    for (const Splat& s : g_splats) places.push_back({{s.at.x, s.at.y - ranDown(s) * 0.5f, s.at.z}});
    for (const Splat& s : g_prints) places.push_back({{s.at.x, s.at.y, s.at.z}, {s.heading.x, s.heading.z, s.foot}});
    for (const FlyingDrop& d : flyingDrops()) places.push_back({{d.at.x, d.at.y, d.at.z}, {}, {d.speed.x, d.speed.y, d.speed.z}, d.size});
}

// The title leaves a whole particle out once its middle is out of the picture (sub_823E0E40, which tests a
// point against the view kept here: eye, rotation, four slopes, near, far). Small ones never show it; large blood
// on the ground vanished and came back as the camera turned. For the draws made here the eye steps back.
constexpr uint32_t kView = 0x8340BE10, kEye = 0x8340BD80, kTarget = 0x8340BD50;
constexpr float kStepBack = 800.0f;
class WiderView {
public:
    WiderView() : eye_(loadVec(kView)) {
        const Vec way = loadVec(kTarget) - loadVec(kEye);
        const float length = std::sqrt(dot(way, way));
        static const bool off = traceEnabled("narrowview");  // as the title tests them (comparisons)
        if (length > 0.001f && !off) store(eye_ - way * (kStepBack / length));
    }
    ~WiderView() { store(eye_); }
    WiderView(const WiderView&) = delete;
    WiderView& operator=(const WiderView&) = delete;

private:
    static void store(Vec v) { storeFloat(kView, v.x), storeFloat(kView + 4, v.y), storeFloat(kView + 8, v.z); }
    Vec eye_;
};

// The parts of the pools under the bodies that the title has just left out for that reason.
void drawLeftOutPools(uint32_t device) {
    static std::array<uint8_t, kTypeSize> slots;
    for (const uint32_t type : {kKill, kLayer}) {
        const uint32_t first = slotAddress(type, 0);
        if (const uint32_t count = load32(first + 116); count == 0 || count > kSlotCount) continue;  // not loaded
        std::array<uint32_t, kSlotCount> out;
        uint32_t left = 0;
        for (uint32_t s = 0; s < kSlotCount; ++s) {
            const uint32_t slot = slotAddress(type, s);
            if (!load32(slot)) continue;
            const Vec at = loadVec(slot + 32);
            const float point[1][4] = {{at.x, at.y, at.z, 1.0f}};
            if (!callGuest(0x823E0E40, {}, point, 1)) out[left++] = s;
        }
        if (!left) continue;
        std::memcpy(slots.data(), memory->host<uint8_t>(first), kTypeSize);
        for (uint32_t s = 0; s < kSlotCount; ++s) {
            if (s < left) std::memcpy(memory->host<uint8_t>(slotAddress(type, s)), slots.data() + out[s] * kSlotSize, kSlotSize);
            else store32(slotAddress(type, s), 0);
        }
        {
            const WiderView wider;
            callGuest(0x8241C630, {device, 0});
            callGuest(0x82389690, {type});
            callGuest(0x8241C630, {device, 3});
        }
        std::memcpy(memory->host<uint8_t>(first), slots.data(), kTypeSize);  // drawing also aged them
    }
}

void drawSplatter() {
    const uint32_t who = load32(0x82B58A58), device = load32(0x833A26B8);
    if (!who || !device) return;
    if (host::settings().enhancedBlood) drawLeftOutPools(device);
    if (g_splats.empty() && g_prints.empty() && flyingDrops().empty()) return;
    const uint32_t first = slotAddress(kLayer, 0);
    if (const uint32_t count = load32(first + 116); count == 0 || count > kSlotCount) return;  // not loaded
    const Vec player = loadVec(who + 0xD80);
    std::vector<const Splat*> left;
    for (const auto* list : {&g_splats, &g_prints})
        for (const Splat& s : *list)
            if (const Vec way = s.at - player; s.age > 0.0f && dot(way, way) < kSeen * kSeen) left.push_back(&s);
    // Drops in the air: the renderer turns their squares into streaks (gpu/d3d11/blood_decals.h).
    std::vector<Splat> drops;
    for (const FlyingDrop& d : flyingDrops()) {
        Splat drop;
        drop.at = d.at, drop.normal = {0, 1, 0}, drop.width = drop.height = 8.0f, drop.alpha = 1.0f, drop.age = 1000.0f;
        drop.ground = true;
        drops.push_back(drop);
    }
    if (gpu::flyingBlood)
        for (const Splat& drop : drops) left.push_back(&drop);
    TZ_TRACE("blooddraw", "[blood] %zu of %zu splats drawn", left.size(), g_splats.size() + g_prints.size());
    if (left.empty()) return;

    static std::array<uint8_t, kTypeSize> slots;
    std::array<uint8_t, 16> direction;
    std::memcpy(slots.data(), memory->host<uint8_t>(first), kTypeSize);
    std::memcpy(direction.data(), memory->host<uint8_t>(kDirections + kLayer * 16), 16);
    callGuest(0x8241C630, {device, 0});  // the caller has just chosen the first tile: draw in all of them
    const WiderView wider;
    while (!left.empty()) {
        const Vec normal = left.front()->normal;
        uint32_t used = 0;
        for (uint32_t s = 0; s < kSlotCount; ++s) store32(slotAddress(kLayer, s), 0);
        std::erase_if(left, [&](const Splat* s) {
            if (used == kSlotCount || dot(s->normal, normal) < 0.9995f) return false;
            writeSlot(slotAddress(kLayer, used++), slots.data() + 116, *s);
            return true;
        });
        storeDirection(normal);
        // An unused slot 0 would lose the type's picture and blending; it always holds a splat here.
        callGuest(0x82389690, {kLayer});
    }
    std::memcpy(memory->host<uint8_t>(first), slots.data(), kTypeSize);
    std::memcpy(memory->host<uint8_t>(kDirections + kLayer * 16), direction.data(), 16);
    callGuest(0x8241C630, {device, 3});
}

}  // namespace tz::blood
