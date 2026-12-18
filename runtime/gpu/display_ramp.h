#pragma once
// The display ramp: the 256-entry gamma table the title's D3D loads into the video output
// (Xenos display controller: DC_LUT_RW_INDEX 0x1922, DC_LUT_30_COLOR 0x1925, 10 bits per channel,
// red in bits 20-29, green 10-19, blue 0-9). The console applies it to every scanned-out pixel.
// Tenchu Z loads 0.097 + 0.903 x at start (black at 99/1023): its shadows were brighter on a TV
// than a PC showed without it (#27). The renderer applies it at presentation ([display] console_gamma).
#include <array>
#include <cstdint>

namespace tz::gpu {

using DisplayRamp = std::array<uint32_t, 256>;  // DC_LUT_30_COLOR words

// Counts changes of the ramp (0: never loaded; the identity is in effect).
uint32_t displayRampGeneration();
// The current ramp; false when it is the identity.
bool displayRamp(DisplayRamp* out);

}  // namespace tz::gpu
