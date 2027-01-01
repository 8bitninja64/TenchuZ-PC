#pragma once
// Blood on the player's sword ([extras] bloody_sword). kernel/blood_sword.cpp tells where the player's hands
// hold a weapon in each frame and how much blood is on it; the renderer finds the weapon among the draws by
// that place (its world matrix is the hand bone's), stains it, and tells how long the blade is.
#include <atomic>
#include <array>
#include <cmath>
#include <mutex>

namespace tz::gpu {

struct BladePose {
    float rows[4][3]{};  // the weapon's axes and place in the world; the blade points along -z
    float amount = 0;    // 0 clean .. 1
};
struct BladeStain {
    float amount = 0;
    int hand = 0;  // 0 right, 1 left
};

class BladeBlood {
public:
    static void publish(const std::array<BladePose, 2>& hands) {
        std::lock_guard lock(mutex_);
        frames_[next_ = (next_ + 1) % frames_.size()] = hands;
        active_ = active_ * 2u | unsigned(hands[0].amount > 0.0f || hands[1].amount > 0.0f);
        // Drawing is some frames behind: until all the kept frames are clean.
        any_ = (active_ & ((1u << frames_.size()) - 1u)) != 0;
    }
    static bool any() { return any_; }
    // world: 4 rows of 4, as the title's mesh shaders have it (c8-c11).
    static bool find(const float* world, BladeStain& stain) {
        std::lock_guard lock(mutex_);
        for (size_t back = 0; back < frames_.size(); ++back) {
            const auto& hands = frames_[(next_ + frames_.size() - back) % frames_.size()];
            for (int hand = 0; hand < 2; ++hand) {
                if (!(hands[hand].amount > 0.0f)) continue;
                bool same = true;
                for (int row = 3; same && row >= 0; --row)
                    for (int i = 0; same && i < 3; ++i)
                        same = std::fabs(world[row * 4 + i] - hands[hand].rows[row][i]) < (row == 3 ? 0.1f : 0.005f);
                if (!same) continue;
                stain.amount = hands[hand].amount, stain.hand = hand;
                return true;
            }
        }
        return false;
    }
    // Set by the renderer when it has drawn the weapon in that hand; the kernel side takes `seen` away.
    static inline std::atomic<float> length[2]{};
    static inline std::atomic<bool> seen[2]{};
    // The scene composite's g_fKillBlurTimer: the title's white flash as a stealth kill strikes.
    static inline std::atomic<float> flash{0.0f};

private:
    static inline std::mutex mutex_;
    static inline std::array<std::array<BladePose, 2>, 8> frames_{};
    static inline size_t next_ = 0;
    static inline unsigned active_ = 0;
    static inline std::atomic<bool> any_{false};
};

}  // namespace tz::gpu
