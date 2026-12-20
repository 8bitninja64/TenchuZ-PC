#pragma once
// [input] left/right_stick_deadzone and _sensitivity (issue #30): each stick's own dead zone
// and sensitivity, applied to the controller (and Android touch) sticks before the game sees
// them. Deadzone 0 and sensitivity 100 return the input unchanged (the original feel); the
// game keeps its own dead zone on top.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tz::host {

// deadzonePercent 0-50: tilt below it reads as centered, the rest is stretched back to full
// range (radial, so diagonals keep their direction). sensitivityPercent 50-200: the tilt is
// multiplied by it, capped at full tilt (above 100 full speed comes earlier, below 100 it is
// never reached).
inline void shapeStick(int16_t& x, int16_t& y, int deadzonePercent, int sensitivityPercent) {
    if (deadzonePercent <= 0 && sensitivityPercent == 100) return;
    const float fx = x / 32767.0f, fy = y / 32767.0f;
    const float magnitude = std::sqrt(fx * fx + fy * fy);
    const float dead = std::clamp(deadzonePercent, 0, 50) / 100.0f;
    if (magnitude <= dead || magnitude <= 0.0f) {
        x = y = 0;
        return;
    }
    float shaped = (std::min(magnitude, 1.0f) - dead) / (1.0f - dead);
    shaped = std::min(shaped * std::clamp(sensitivityPercent, 50, 200) / 100.0f, 1.0f);
    const float scale = shaped / magnitude;
    x = int16_t(std::lround(std::clamp(fx * scale, -1.0f, 1.0f) * 32767.0f));
    y = int16_t(std::lround(std::clamp(fy * scale, -1.0f, 1.0f) * 32767.0f));
}

}  // namespace tz::host
