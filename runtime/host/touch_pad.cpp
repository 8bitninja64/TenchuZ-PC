#include "host/touch_pad.h"

#include "host/settings.h"

#include <chrono>
#include <mutex>

namespace tz::host {
namespace {
std::mutex mutex;
bool active = false;
VirtualPad current;
// A quick tap can be shorter than one game frame (and the emulator's frames are slower still): a
// button pressed since the last reads stays reported until it was read a few times and 60 ms passed.
uint16_t pending = 0;
int pendingReads = 0;
std::chrono::steady_clock::time_point pendingSince;
TouchSettingsListener touchListener = nullptr;
}  // namespace

void setTouchSettingsListener(TouchSettingsListener listener) { touchListener = listener; }

void applyTouchSettings() {
    if (!touchListener) return;
    const Settings& st = settings();
    touchListener(st.touchControls, st.touchOpacity);
}

void setTouchPad(bool shown, const VirtualPad& state) {
    std::lock_guard lock(mutex);
    const uint16_t pressedNow = uint16_t(state.buttons & ~current.buttons);
    active = shown;
    current = shown ? state : VirtualPad{};
    if (!shown) {
        pending = 0;
    } else if (pressedNow) {
        pending |= pressedNow;
        pendingReads = 0;
        pendingSince = std::chrono::steady_clock::now();
    }
}

bool touchPadState(VirtualPad& out) {
    std::lock_guard lock(mutex);
    if (!active) return false;
    out = current;
    if (pending) {
        out.buttons |= pending;
        if (++pendingReads >= 3 && std::chrono::steady_clock::now() - pendingSince >= std::chrono::milliseconds(60))
            pending = 0;
    }
    return true;
}

}  // namespace tz::host
