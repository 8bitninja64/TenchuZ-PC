#pragma once
// The models the stage is made of, as the renderer finds them in the title's draws: by the address of their
// vertex data. Written between two frames by the title's thread (kernel/stage_scene.cpp).
#include "gpu/ray_tree.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace tz::gpu {

// What a model of the stage's sky is. The title marks them itself (bits 0x400 and 0x800 of a model's flags).
enum class SkyPart : uint8_t { None, Dome, Clouds, Ring };

struct StageSky {
    static constexpr int kMost = 8;
    std::atomic<uint32_t> vertices[kMost]{};  // physical address, 0 = unused
    std::atomic<SkyPart> part[kMost]{};
    std::atomic<float> light[3]{};            // the way to the stage's main light
};
inline StageSky g_stageSky;

inline SkyPart skyPart(uint32_t vertices) {
    for (int i = 0; i < StageSky::kMost; ++i) {
        const uint32_t known = g_stageSky.vertices[i].load(std::memory_order_relaxed);
        if (!known) return SkyPart::None;
        if (known == vertices) return g_stageSky.part[i].load(std::memory_order_relaxed);
    }
    return SkyPart::None;
}

}  // namespace tz::gpu

// The stage's shape (every model but its sky), for what the title has no answer to: what lies under a roof,
// where light is blocked. Made on a worker when a stage is ready, never changed afterwards.
namespace tz::gpu {

struct StageShape {
    uint32_t number = 0;             // another stage, another number
    std::vector<float> points;       // x, y, z
    std::vector<uint32_t> corners;   // three for each triangle
    float low[3]{}, high[3]{};
    // The highest place above each spot of the ground, in squares of `cell` from `corner`; kOpen = only sky.
    static constexpr float kOpen = -1e6f;
    std::vector<float> roofs;
    uint32_t across = 0, along = 0;  // squares in x, in z
    float corner[2]{}, cell = 20.0f;
    RayTree tree;  // all but leaves, for rays of light
    bool open(float x, float y, float z) const {  // rain reaches this place
        const float u = (x - corner[0]) / cell, v = (z - corner[1]) / cell;
        if (!(u >= 0.0f && v >= 0.0f && u < float(across) && v < float(along))) return true;
        return y > roofs[size_t(v) * across + size_t(u)] - 15.0f;
    }
};

inline std::mutex g_stageShapeMutex;
inline std::shared_ptr<const StageShape> g_stageShape;
inline std::shared_ptr<const StageShape> stageShape() {
    std::lock_guard lock(g_stageShapeMutex);
    return g_stageShape;
}

}  // namespace tz::gpu
