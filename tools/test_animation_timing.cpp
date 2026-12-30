#include "gpu/picture_fade.h"
#include "host/animation_timing.h"
#include "host/settings.h"
#include <cassert>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

int main() {
    using tz::host::advanceFrameAtlas;
    for (int fps : {15, 30, 60, 120, 144, 240}) {
        float fraction = 0;
        uint32_t frame = 0;
        for (int i = 0; i < fps * 10; ++i)
            advanceFrameAtlas(fraction, frame, 30.0 / fps, 1000);
        assert(frame == 300);
        assert(std::abs(fraction) < 0.001f);
    }
    float fraction = 0;
    uint32_t frame = 15;
    assert(!advanceFrameAtlas(fraction, frame, 0.25, 16));
    assert(frame == 15);
    assert(advanceFrameAtlas(fraction, frame, 2.75, 16));
    assert(frame == 2 && fraction == 0);
    for (double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
        assert(!advanceFrameAtlas(fraction, frame, invalid, 16));
        assert(frame == 2 && fraction == 0);
    }
    assert(!advanceFrameAtlas(fraction, frame, 1, 0));

    // Picture fade: every picture, next picture and blend survives the trip through the offset, and offsets
    // without marks (whole pictures, smooth scrolling) are left alone.
    using namespace tz::gpu;
    for (int cell = 0; cell < 256; ++cell)
        for (int next = 0; next < 256; ++next)
            for (float blend : {0.01f, 0.25f, 0.5f, 0.98f}) {
                const float u0 = float(cell % 16) / 16, v0 = float(cell / 16) / 16;
                const float u1 = float(next % 16) / 16, v1 = float(next / 16) / 16;
                float u = u0, v = v0;
                PictureFade fade;
                assert(!readPictureFade(u, v, fade));
                assert(markPictureFade(u, v, u1, v1, blend));
                assert(std::abs(u - u0) < 1e-4f && std::abs(v - v0) < 1e-4f);
                assert(readPictureFade(u, v, fade));
                assert(fade.u == u1 - u0 && fade.v == v1 - v0 && std::abs(fade.blend - blend) < 0.01f);
            }
    int mistaken = 0;
    for (int i = 0; i < 1000000; ++i) {
        PictureFade fade;
        const double scroll = double(i) * 16.62e-6;
        mistaken += readPictureFade(float(scroll - std::floor(scroll)), 0.0f, fade);
        mistaken += readPictureFade(float(scroll - std::floor(scroll)), float(scroll * 0.37 - std::floor(scroll * 0.37)), fade);
    }
    assert(mistaken == 0);
    float whole = 0.25f, third = 1.0f / 3.0f;
    assert(!markPictureFade(whole, third, 0.5f, 0.0f, 0.5f) && whole == 0.25f);

    // A cinematic temporarily limits presentation without overwriting the user's
    // gameplay setting. Gameplay resumes after the player stops reporting frames.
    using namespace tz::host;
    editableSettings().frameRateLimit = 120;
    assert(activeFrameRateLimit() == 120);
    for (int limit : {0, 30, 60, 120, 144, 240}) {
        editableSettings().frameRateLimit = limit;
        noteCutsceneFrame();
        assert(activeFrameRateLimit() == 30);
        assert(settings().frameRateLimit == limit);
    }
    editableSettings().frameRateLimit = 120;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(activeFrameRateLimit() == 120);
}
