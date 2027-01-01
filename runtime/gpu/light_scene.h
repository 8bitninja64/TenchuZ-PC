#pragma once
// What the real-time light ([graphics] real_time_light) knows of the running game: the stage's lanterns, lamps
// and fires, and the bodies that stand in their light. Written between two frames by the title's thread
// (kernel/light_scene.cpp), read by the renderer (d3d11/ray_light.h).
#include <array>
#include <cstdint>
#include <mutex>
#include <vector>

namespace tz::gpu {

struct Lamp {
    float at[3]{};
    float reach = 0;     // no light beyond
    float color[3]{};
    float frame = 0;     // this near to it nothing blocks the light: its own paper, frame and roof
};
// A part of a body: a line with a thickness that changes along it.
struct Limb {
    float from[3]{}, fromRadius = 0;
    float to[3]{}, toRadius = 0;
};
struct Body {
    static constexpr int kLimbs = 14;
    float middle[3]{}, radius = 0;  // all of it is in this ball
    std::array<Limb, kLimbs> limbs{};
};
struct LightScene {
    uint64_t frame = 0;       // the title's frame it belongs to
    std::vector<Lamp> lamps;  // the nearest ones
    std::vector<Body> bodies;
    float mainLight[3]{};     // the way to the moon or the sun
};

class LightScenes {
public:
    static void publish(LightScene scene) {
        std::lock_guard lock(mutex_);
        count_ = scene.frame;
        kept_[count_ % kept_.size()] = std::move(scene);
    }
    // The renderer is up to some frames behind: the scene of the frame it draws, else the newest.
    static LightScene get(uint64_t frame) {
        std::lock_guard lock(mutex_);
        const LightScene& wanted = kept_[frame % kept_.size()];
        return wanted.frame == frame ? wanted : kept_[count_ % kept_.size()];
    }

private:
    static inline std::mutex mutex_;
    static inline std::array<LightScene, 8> kept_{};
    static inline uint64_t count_ = 0;
};

}  // namespace tz::gpu
