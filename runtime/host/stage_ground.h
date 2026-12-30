#pragma once
// The height at which the player entered the stage: the ground the low-lying haze ([color]
// haze_height_falloff) is measured from. Written by the title's thread at each swap (null_gpu.cpp).
#include <atomic>

namespace tz::host {
inline std::atomic<float> g_stageGround{0.0f};
}
