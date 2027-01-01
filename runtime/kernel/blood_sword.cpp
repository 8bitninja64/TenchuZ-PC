// Blood on the player's sword ([extras] bloody_sword, blood.h). A killing blow within reach of the blade
// stains it (the renderer does, gpu/blade_blood.h). Nearly all of these moves end with the ninja standing
// up and swinging the blade once more: that swing throws the blood off, as drops that fly on the way the
// blade was going and leave small splats where they land. Blood that is not thrown off then goes with the
// next fast swing, or dries. Nothing of the title's own state is changed.
#include "kernel/blood_parts.h"
#include "kernel/kernel.h"
#include "gpu/blade_blood.h"
#include "host/settings.h"
#include "guest/host.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace tz::blood {
namespace {

constexpr uint32_t kHands[2] = {10, 17};        // the bones that hold a weapon: right, left
constexpr float kGuard = 12.0f;                 // where the blade begins, from the bone along -z
constexpr float kReach = 230.0f;                // from the hand to the victim, on the ground
constexpr uint32_t kChest = 23;
constexpr float kLying = 50.0f;                 // a chest lower than this
constexpr float kSteppedAway = 100.0f;
constexpr float kStanding = 95.0f;              // the ninja's own chest, higher than this
constexpr float kAfterBlow = 870.0f;            // ms: before that, a fast blade is still following through
constexpr float kSwing = 900.0f, kHardSwing = 1500.0f;  // units a second at the tip
constexpr float kCalmAfter = 1250.0f, kCalmSwing = 260.0f;  // a pose without a swing, over a body on the ground
constexpr float kDryAfter = 30000.0f, kDried = 36000.0f;  // ms
constexpr float kUnseen = 300.0f;               // ms: the blade is not in the picture, or put away
constexpr float kGravity = 981.0f;              // a unit is a centimetre
constexpr int kDrops = 56;                      // of a whole blade
constexpr size_t kMostDrops = 60;               // in the air (a draw holds 64 squares)

struct Hand {
    float amount = 0;
    Vec base, tip;           // at the last look
    bool known = false, flinging = false;
    float speed = 0;
    float unseen = 0;        // ms since the renderer last drew the weapon in it
    float owed = 0;          // drops not thrown yet
};
std::array<Hand, 2> g_hands;
uint32_t g_who = 0;
float g_since = 0, g_sinceLook = 0;
bool g_soak = false;  // the blade is getting bloody
std::vector<FlyingDrop> g_drops;
// Some stealth kills show no blood of the title's: its white flash tells when the blade strikes.
float g_killed = 0, g_flashed = 0;  // ms left to wait for the flash after a kill, for blood after the flash
bool g_flash = false;

void stain(Hand& hand) {
    hand.amount = (std::max)(hand.amount, 0.05f), hand.owed = 0.0f, hand.flinging = false;
    hand.unseen = kUnseen;  // until the renderer meets it
    g_soak = true, g_since = 0.0f, g_flashed = g_killed = 0.0f;
}

float chestHeight(uint32_t who) { return boneOf(who, kChest).at.y - readFloat(who + 0xD84); }

// Is the killing itself over? The blade is also fast while it is pulled out of a victim held upright, so
// that is once the body lies on the ground, or the ninja has stepped away from it.
// And only when he stands: some kills go on with him crouched over the body.
enum class Body { held, left, down };
Body victim(uint32_t who) {
    const Vec place = readVec(who + 0xD80);
    uint32_t body = 0;
    float nearest = 400.0f * 400.0f;
    for (uint32_t i = 0, count = (std::min)(load32(0x82B58E6C), 64u); i < count; ++i) {
        const uint32_t c = load32(0x82B57930 + i * 4);
        if (!c || c == who || readFloat(c + 0x118C) > 0.0f) continue;
        const Vec way = readVec(c + 0xD80) - place;
        if (dot(way, way) < nearest) nearest = dot(way, way), body = c;
    }
    if (!body || chestHeight(body) < kLying) return Body::down;
    return nearest > kSteppedAway * kSteppedAway ? Body::left : Body::held;
}

void throwDrop(const Hand& hand, Vec base, Vec tip, float seconds) {
    if (g_drops.size() >= kMostDrops) return;
    // Mostly from the outer half, between the last look and this one.
    const float along = std::sqrt(random(0.12f, 1.0f)), when = random(0.0f, 1.0f);
    const Vec before = hand.base + (hand.tip - hand.base) * along, now = base + (tip - base) * along;
    Vec speed = (now - before) * (1.0f / seconds);
    const float length = std::sqrt(dot(speed, speed));
    if (length < 1.0f) return;
    const float wanted = std::clamp(length * random(0.35f, 0.75f), 220.0f, 950.0f), spread = 0.13f * wanted;
    speed = speed * (wanted / length) + Vec{random(-spread, spread), random(-spread, spread) + 40.0f, random(-spread, spread)};
    FlyingDrop drop;
    drop.at = before + (now - before) * when, drop.speed = speed, drop.size = random(0.5f, 1.0f);
    drop.size *= drop.size * 1.3f;
    // Where it lands, found now: its curve in a few straight pieces.
    constexpr float kStep = 0.13f;
    Vec at = drop.at;
    drop.left = 900.0f;
    for (int i = 0; i < 7; ++i) {
        const Vec next = at + speed * kStep - Vec{0, 0.5f * kGravity * kStep * kStep, 0};
        speed.y -= kGravity * kStep;
        Wall wall;
        if (castRay(at, next, wall)) {
            const Vec way = wall.at - at, whole = next - at;
            drop.left = (float(i) + std::sqrt(dot(way, way) / (std::max)(dot(whole, whole), 1e-3f))) * kStep * 1000.0f;
            if (wall.fixed) addDrop(wall, 3.5f + 7.5f * drop.size, drop.left);
            break;
        }
        at = next;
    }
    g_drops.push_back(drop);
}

void look(uint32_t who, float seconds) {
    const bool moving = load32(who + 0x1220) != 0;  // in the middle of a move, not standing or walking
    const Body body = moving && g_since > kAfterBlow && chestHeight(who) > kStanding ? victim(who) : Body::held;
    const float enough = !moving ? kHardSwing : body == Body::down && g_since > kCalmAfter ? kCalmSwing : kSwing;
    for (int i = 0; i < 2; ++i) {
        Hand& hand = g_hands[i];
        const Bone bone = boneOf(who, kHands[i]);
        const float length = gpu::BladeBlood::length[i] > 0.0f ? float(gpu::BladeBlood::length[i]) : 60.0f;
        const Vec base = bone.at - bone.z * kGuard, tip = bone.at - bone.z * length, way = tip - hand.tip;
        const float now = std::sqrt(dot(way, way)) / seconds;
        // Between two animations the blade jumps for one frame: no swing.
        const float speed = (std::min)(now, std::exchange(hand.speed, now) * 2.5f);
        if (std::exchange(hand.known, true) && hand.amount > 0.0f && hand.unseen < kUnseen && !g_soak) {
            // The last swing of the move that killed; any hard one once it is over.
            const bool pose = g_since > kAfterBlow && (!moving || body != Body::held);
            if (pose && speed > enough) hand.flinging = true;
            if (hand.flinging) {
                const float gone = (std::min)(hand.amount, seconds / 0.10f * std::clamp(speed / kHardSwing, 0.6f, 1.5f));
                hand.amount -= gone, hand.owed += gone * float(kDrops);
                if (hand.amount < 0.04f) hand.amount = 0.0f;
            } else if (speed > kHardSwing) {
                hand.owed += seconds * 25.0f;  // a few come off in any fast movement
            }
            if (hand.flinging && speed < 0.5f * enough) hand.flinging = false;
            for (; hand.owed >= 1.0f; hand.owed -= 1.0f) throwDrop(hand, base, tip, seconds);
            TZ_TRACE("sword", "[sword] hand %d speed %.0f since %.2f body %d blood %.2f, %zu drops in the air", i, speed, g_since / 1000.0f, int(body), hand.amount,
                     g_drops.size());
        }
        hand.base = base, hand.tip = tip;
    }
}

}  // namespace

const std::vector<FlyingDrop>& flyingDrops() { return g_drops; }

void swordStruck(Vec wound) {
    if (!host::settings().bloodySword || !g_who) return;
    for (int i = 0; i < 2; ++i) {
        const Vec way = boneOf(g_who, kHands[i]).at - wound;
        if (way.x * way.x + way.z * way.z > kReach * kReach || std::fabs(way.y) > 400.0f) continue;
        stain(g_hands[i]);
    }
    TZ_TRACE("sword", "[sword] a killing blow: blood on the blade %s", g_soak ? "yes" : "no");
}

void swordKilled() { g_killed = 15000.0f; }

void applySword(uint32_t who, float ms) {
    const bool on = who && host::settings().bloodySword;
    if (!on || who != g_who) {
        const bool clean = !g_who;
        g_hands = {}, g_drops.clear(), g_soak = false, g_who = on ? who : 0, g_killed = g_flashed = 0.0f;
        if (!clean) gpu::BladeBlood::publish({});
        if (!on) return;
    }
    for (FlyingDrop& d : g_drops) {
        const float seconds = (std::min)(ms, d.left) / 1000.0f;
        d.at = d.at + d.speed * seconds - Vec{0, 0.5f * kGravity * seconds * seconds, 0};
        d.speed.y -= kGravity * seconds, d.left -= ms;
    }
    std::erase_if(g_drops, [](const FlyingDrop& d) { return d.left <= 0.0f; });
    const bool flash = gpu::BladeBlood::flash >= 0.95f;
    if (flash && !g_flash && g_killed > 0.0f) g_flashed = 300.0f, g_killed = 0.0f;
    g_flash = flash, g_killed -= ms;
    if (g_flashed > 0.0f && (g_flashed -= ms) <= 0.0f) {
        for (Hand& hand : g_hands) stain(hand);
        TZ_TRACE("sword", "[sword] a kill without blood: blood on the blade yes");
    }
    if (g_hands[0].amount <= 0.0f && g_hands[1].amount <= 0.0f) {
        if (gpu::BladeBlood::any()) gpu::BladeBlood::publish({});
        for (Hand& hand : g_hands) hand.known = false;
        return;
    }
    g_since += ms;
    std::array<gpu::BladePose, 2> poses;
    bool wet = false;
    for (int i = 0; i < 2; ++i) {
        Hand& hand = g_hands[i];
        if (hand.amount <= 0.0f) continue;
        if (g_soak) hand.amount = (std::min)(hand.amount + ms / 140.0f, 1.0f);
        if (g_since > kDryAfter) hand.amount = (std::max)(hand.amount - ms / (kDried - kDryAfter), 0.0f);
        // Put away, or no weapon in this hand: wiped.
        hand.unseen = gpu::BladeBlood::seen[i].exchange(false) ? 0.0f : hand.unseen + ms;
        if (hand.unseen > 1500.0f) hand.amount = 0.0f;
        wet |= g_soak && hand.amount < 1.0f && hand.amount > 0.0f;
        const Bone bone = boneOf(who, kHands[i]);
        const Vec rows[4] = {bone.x, bone.y, bone.z, bone.at};
        for (int r = 0; r < 4; ++r) poses[i].rows[r][0] = rows[r].x, poses[i].rows[r][1] = rows[r].y, poses[i].rows[r][2] = rows[r].z;
        poses[i].amount = hand.amount;
    }
    g_soak = wet;
    gpu::BladeBlood::publish(poses);
    // Speeds need a little time between two looks: at a high frame rate, not every frame.
    if ((g_sinceLook += ms) < 12.0f) return;
    look(who, std::exchange(g_sinceLook, 0.0f) / 1000.0f);
}

}  // namespace tz::blood
