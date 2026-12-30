#pragma once
// [extras] combat_shake: a short camera shake when a fight lands a hit. New: the title only shakes its
// camera when the ninja tires on a ceiling. Drawing only: the offset moves the eye and its target
// alike, for the view of one frame, so directions and the title's own camera state stay.
#include <algorithm>
#include <cmath>

namespace tz::host {

class CombatShake {
public:
    static constexpr float kSeconds = 0.35f;  // a full hit's length
    static constexpr float kUnits = 9.0f;     // its reach at 100% (a character is about 170 tall)

    // A hit, 0 to 1. A weaker one during a stronger one changes nothing.
    void hit(float power) { energy_ = (std::max)(energy_, std::clamp(power, 0.0f, 1.0f)); }

    // Advances by the frame's seconds and moves eye and target (x, y, z) sideways and up.
    void apply(float seconds, float strength, float eye[3], float target[3]) {
        if (energy_ <= 0.0f) {
            time_ = 0.0f;
            return;
        }
        time_ += seconds;
        const float reach = strength * kUnits * energy_ * energy_;
        // Two sines per axis: smooth between frames at every frame rate, and never quite repeating.
        const float side = reach * (0.65f * std::sin(time_ * 82.0f) + 0.35f * std::sin(time_ * 131.0f + 1.3f));
        const float up = reach * (0.65f * std::sin(time_ * 97.0f + 0.7f) + 0.35f * std::sin(time_ * 149.0f));
        energy_ = (std::max)(0.0f, energy_ - seconds / kSeconds);
        const float dx = target[0] - eye[0], dz = target[2] - eye[2], flat = std::sqrt(dx * dx + dz * dz);
        if (flat < 1.0f) return;  // straight up or down
        const float move[3] = {side * dz / flat, up, -side * dx / flat};
        for (int i = 0; i < 3; ++i) eye[i] += move[i], target[i] += move[i];
    }
    bool active() const { return energy_ > 0.0f; }

private:
    float energy_ = 0.0f, time_ = 0.0f;
};

}  // namespace tz::host
