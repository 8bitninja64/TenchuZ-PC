#include "host/aspect.h"

#include <algorithm>
#include <mutex>

#include "host/settings.h"
#include "kernel/kernel.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

namespace tz::host {

float monitorAspect() {
#ifdef _WIN32
    const int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    return width > 0 && height > 0 ? float(width) / float(height) : 0.0f;
#else
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
    return mode && mode->w > 0 && mode->h > 0 ? float(mode->w) / float(mode->h) : 0.0f;
#endif
}

float pictureAspect() {
    static float aspect = 0.0f;
    static std::once_flag once;
    std::call_once(once, [] {
        float wanted = settings().aspectRatio;
        const bool automatic = wanted <= 0.0f;
        if (automatic) wanted = monitorAspect();
        // Narrower screens (16:10, 4:3) keep the original 16:9 picture, letterboxed.
        aspect = std::clamp(wanted, 16.0f / 9.0f, kMaxAspectRatio);
        if (aspect > 16.0f / 9.0f + 0.01f || automatic)
            logf("[display] picture aspect %.3f (%s)", aspect, automatic ? "monitor" : "aspect_ratio");
        else
            aspect = 16.0f / 9.0f;
    });
    return aspect;
}

float wideFactor() { return pictureAspect() / (16.0f / 9.0f); }

}  // namespace tz::host
