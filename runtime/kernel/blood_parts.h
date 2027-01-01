#pragma once
// What blood_splatter.cpp and blood_sword.cpp share: vectors, the title's ray test, bones, splats.
#include "gpu/blood_place.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

#include <cstdint>
#include <cstring>
#include <vector>

namespace tz::blood {

struct Vec {
    float x = 0, y = 0, z = 0;
};
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

inline float readFloat(uint32_t address) {
    const uint32_t bits = load32(address);
    float value;
    std::memcpy(&value, &bits, 4);
    return value;
}
inline Vec readVec(uint32_t address) { return {readFloat(address), readFloat(address + 4), readFloat(address + 8)}; }
float random(float least, float most);

struct Wall {
    Vec at, normal;
    bool fixed = false;  // part of the stage, not a door or another thing that moves
};
bool castRay(Vec from, Vec to, Wall& wall);

struct Bone {
    Vec x, y, z, at;
};
Bone boneOf(uint32_t who, uint32_t index);  // of a character

// A drop from the sword that lands after `flight` ms.
void addDrop(const Wall& wall, float size, float flight);

// ---- The sword (blood_sword.cpp) -------------------------------------------------------------

// A drop in the air, drawn as a streak along its way.
struct FlyingDrop {
    Vec at, speed;
    float size = 0;
    float left = 0;   // ms
};
void applySword(uint32_t who, float ms);  // every frame; who 0: no stage
void swordStruck(Vec wound);              // a killing blow, and the ground under it
void swordKilled();                       // the player dealt a stealth kill's damage
const std::vector<FlyingDrop>& flyingDrops();

}  // namespace tz::blood
