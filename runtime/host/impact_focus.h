#pragma once
// [extras] impact_focus: when a fight lands a hit, the picture pulls towards the player for a moment.
// Drawing only: game time, animations and the camera go on untouched. Hits and frame times come from the
// title's thread, the renderer reads the strength.
#include <algorithm>
#include <atomic>

namespace tz::host {

class ImpactFocus {
public:
    static constexpr float kSeconds = 0.22f;  // a full hit's length

    // A hit, 0 to 1. A weaker one during a stronger one changes nothing.
    void hit(float power) { energy_ = (std::max)(energy_.load(), std::clamp(power, 0.0f, 1.0f)); }
    void advance(float seconds) { energy_ = (std::max)(0.0f, energy_.load() - (std::max)(seconds, 0.0f) / kSeconds); }
    void clear() { energy_ = 0.0f; }
    // Eased out: strongest at the hit, no edge at its end.
    float strength() const {
        const float e = energy_;
        return e * e * (3.0f - 2.0f * e);
    }

private:
    std::atomic<float> energy_{0.0f};
};
inline ImpactFocus g_impactFocus;

}  // namespace tz::host
