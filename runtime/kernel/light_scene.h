#pragma once
#include <cstdint>
namespace tz::light_scene {
// Once a frame on the title's thread, between two frames: lamps and bodies for the real-time light
// (gpu/light_scene.h).
void applyFrame(uint64_t frame);
}
