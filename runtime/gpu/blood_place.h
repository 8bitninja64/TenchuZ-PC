#pragma once
#include <atomic>

namespace tz::gpu {

// Where kernel/blood*.cpp has put blood in this frame, for the renderer (d3d11/blood_decals.h).
struct BloodPlace {
    float center[3];
    // A footprint, drawn from a formula instead of the title's picture: where the toes point (x, z), and
    // 1 for a right foot, -1 for a left one, 0 for blood that is none.
    float foot[3]{};
    // A drop in the air (kernel/blood_sword.cpp), drawn as a streak: its speed, and its size (0: none).
    float speed[3]{};
    float drop = 0;
};
// The renderer can draw drops in the air (without it they would show as flat squares).
inline std::atomic<bool> flyingBlood{false};

}  // namespace tz::gpu
