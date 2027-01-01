#pragma once
// Skies and weather of this port ([weather] in TenchuZ.ini). Only for the picture and the sound: guards see
// and hear as always. The title's thread moves it on once a frame (kernel/stage_scene.cpp); the renderer
// and the sound read it.
#include <atomic>
#include <cstdint>

namespace tz::host::weather {

enum Sky { kOriginalSky, kStarry, kFullMoon, kStormy };
enum Kind { kNone, kRain, kSnow, kStorm };

// The drops fall in a box of this size around the camera, and come back at its other side.
inline constexpr float kBox[3] = {2000.0f, 1400.0f, 2000.0f};

struct State {
    std::atomic<float> seconds{0.0f};    // of weather, standing still while the menu pauses the game
    std::atomic<float> flash{0.0f};      // how bright the lightning is now, 0 to 1
    std::atomic<float> bolt{0.0f};       // the same for the bolt itself
    std::atomic<float> boltSeed{0.0f};
    std::atomic<float> flashX{0.0f}, flashZ{1.0f};  // the way to it, level
    std::atomic<float> strength{0.0f};   // of the rain or snow, 0 to 1, rising and falling slowly
    std::atomic<int> kind{kNone};        // what falls now (the one before, while it stops)
    std::atomic<bool> strike{false};     // the next lightning at once (control command "strike")
    std::atomic<float> gust{0.0f};       // the wind, about 0 to 1
    std::atomic<float> fallen{0.0f};     // how far rain or snow has fallen; starts again after 64 * kBox[1]
    std::atomic<float> drift[2]{};       // how far the wind has carried it (x, z), within kBox
    std::atomic<float> wind[2]{};        // the wind itself, units a second
    std::atomic<float> speed{0.0f};      // of the falling, units a second
    std::atomic<float> soaked{0.0f};     // how wet the open ground is, 0 to 1
    std::atomic<float> cover{0.0f};      // how much snow lies on it
    std::atomic<float> outdoors{1.0f};   // how much of the sky there is around the player, for the sound
    std::atomic<bool> stage{false};      // a stage is there
    std::atomic<uint32_t> thunders{0};   // counts the lightnings heard; the last one:
    std::atomic<float> thunderLoudness{0.0f}, thunderSide{0.0f};
};
inline State g_state;

}  // namespace tz::host::weather
