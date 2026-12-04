#pragma once
// Back + Start opens the menu, but nobody presses both in the same frame: the first one used to
// reach the game on its own for a few frames (Back alone opens the map, which muffles the sound;
// issue #15). The gate holds a lone Back or Start back for a short window. If the other button
// follows, the game never sees either. If the button is released inside the window, the game
// gets it afterwards as a short tap; held past the window, it passes as usual.
#include <cstdint>

namespace tz::host {

struct ComboGate {
    static constexpr uint16_t kStart = 0x0010;
    static constexpr uint16_t kBack = 0x0020;
    static constexpr uint16_t kPair = kStart | kBack;
    static constexpr uint64_t kWindowMs = 250;  // longer than the gap between two "simultaneous" presses (150 leaked)
    static constexpr uint64_t kTapMs = 100;     // a few game frames at 30 fps

    uint64_t pendingSince = 0;  // a lone Back/Start is being held back since (0: none)
    uint16_t pendingBit = 0;
    bool passing = false;       // held past the window: goes through until released
    uint64_t tapUntil = 0;      // a withheld press is replayed until then
    uint16_t tapBit = 0;

    // The buttons the game should see now. `combo`: Back + Start is down (on any pad).
    uint16_t filter(uint16_t buttons, bool combo, uint64_t nowMs) {
        if (combo) {  // the menu takes it: nothing is pending or replayed
            pendingSince = 0;
            passing = false;
            tapUntil = 0;
            return uint16_t(buttons & ~kPair);
        }
        const uint16_t lone = buttons & kPair;
        if (lone) {
            if (passing) return buttons;
            if (!pendingSince) {
                pendingSince = nowMs ? nowMs : 1;
                pendingBit = lone;
            }
            if (nowMs - pendingSince < kWindowMs) buttons &= ~kPair;
            else passing = true;
        } else {
            if (pendingSince && !passing) {  // released inside the window: replay it as a tap
                tapUntil = nowMs + kTapMs;
                tapBit = pendingBit;
            }
            pendingSince = 0;
            passing = false;
        }
        if (tapUntil && nowMs < tapUntil) buttons |= tapBit;
        else tapUntil = 0;
        return buttons;
    }
};

}  // namespace tz::host
