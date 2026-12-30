#pragma once
// [graphics] smooth_caustics: animated textures of a stage (water caustics on walls, light under bridges)
// are atlases of 16 pictures. The title picks one through a texture offset (material +280, vertex constant
// c28). The time that passed since then travels in the same offset, as less than a tenth of a texel, so the
// renderer knows it for exactly the picture it draws: it blends that picture with the next one.
#include <cmath>
#include <cstdint>

namespace tz::gpu {

struct PictureFade {
    float u = 0, v = 0;  // from the picture's offset to the next one's
    float blend = 0;     // 0 this picture .. 1 the next
};

// Offsets are sixteenths; the marks count in 2^-22: 1-63 in u (the blend), 1-256 in v (the next offset).
constexpr float kFadeUnit = 1.0f / 4194304.0f;
constexpr uint32_t kFadeCell = 4194304 / 16;

// Marks the offset; false when it (or the next one) is not in sixteenths.
inline bool markPictureFade(float& u, float& v, float nextU, float nextV, float blend) {
    const auto sixteenth = [](float x) { return x >= 0.0f && x < 1.0f && x * 16.0f == std::floor(x * 16.0f); };
    if (!sixteenth(u) || !sixteenth(v) || !sixteenth(nextU) || !sixteenth(nextV) || !(blend > 0.0f)) return false;
    u += kFadeUnit * (1.0f + std::round((blend < 1.0f ? blend : 1.0f) * 62.0f));
    v += kFadeUnit * (1.0f + nextU * 16.0f + nextV * 256.0f);
    return true;
}

// Reads the marks. Smoothly scrolling textures use the same constant: both parts have to fit exactly.
inline bool readPictureFade(float u, float v, PictureFade& out) {
    if (!(u > 0.0f && u < 1.0f && v > 0.0f && v < 1.0f)) return false;
    const float x = u / kFadeUnit, y = v / kFadeUnit;
    if (x != std::floor(x) || y != std::floor(y)) return false;
    const uint32_t blend = uint32_t(x) % kFadeCell, next = uint32_t(y) % kFadeCell;
    if (blend < 1 || blend > 63 || next < 1 || next > 256) return false;
    out.u = float((next - 1) % 16) / 16.0f - float(uint32_t(x) / kFadeCell) / 16.0f;
    out.v = float((next - 1) / 16) / 16.0f - float(uint32_t(y) / kFadeCell) / 16.0f;
    out.blend = float(blend - 1) / 62.0f;
    return true;
}

}  // namespace tz::gpu
