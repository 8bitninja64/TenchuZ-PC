#pragma once

namespace tz::gpu {

// Where kernel/blood*.cpp has put blood in this frame, for the renderer (d3d11/blood_decals.h).
struct BloodPlace {
    float center[3];
    // A footprint, drawn from a formula instead of the title's picture: where the toes point (x, z), and
    // 1 for a right foot, -1 for a left one, 0 for blood that is none.
    float foot[3]{};
};

}  // namespace tz::gpu
