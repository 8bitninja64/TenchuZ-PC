// ComboGate (runtime/host/combo_gate.h): the first button of Back + Start never reaches the game
// on its own (issue #15), and lone taps and holds of Back/Start still do.
#include "host/combo_gate.h"

#include <cstdio>

using tz::host::ComboGate;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

int main() {
    constexpr uint16_t kA = 0x1000, kBack = ComboGate::kBack, kStart = ComboGate::kStart;
    {  // Back, then Start 200 ms later: the game sees neither, and nothing afterwards
        ComboGate g;
        bool leaked = false;
        for (uint64_t t = 1000; t < 1200; t += 16) leaked |= (g.filter(kBack, false, t) & kBack) != 0;
        expect(!leaked, "Back before the combo is held back");
        g.filter(kBack | kStart, true, 1200);
        uint16_t after = 0;
        for (uint64_t t = 1216; t < 1600; t += 16) after |= g.filter(0, false, t);
        expect(after == 0, "nothing replayed after the combo");
    }
    {  // a quick tap of Back (80 ms) reaches the game as a tap after release
        ComboGate g;
        uint16_t during = 0;
        for (uint64_t t = 1000; t < 1080; t += 16) during |= g.filter(kBack, false, t);
        expect(!(during & kBack), "tap withheld while down");
        expect(g.filter(0, false, 1080) & kBack, "tap replayed on release");
        expect(g.filter(0, false, 1150) & kBack, "tap still down a few frames later");
        expect(!(g.filter(0, false, 1200) & kBack), "tap ends");
    }
    {  // Start held: withheld for the window, then passes until released, no replay
        ComboGate g;
        expect(!(g.filter(kStart, false, 1000) & kStart), "hold withheld at first");
        expect(!(g.filter(kStart, false, 1240) & kStart), "hold withheld inside the window");
        expect(g.filter(kStart, false, 1250) & kStart, "hold passes after the window");
        expect(g.filter(kStart, false, 1400) & kStart, "hold keeps passing");
        expect(!(g.filter(0, false, 1416) & kStart), "no replay after a passed hold");
    }
    {  // other buttons are untouched
        ComboGate g;
        expect(g.filter(kA, false, 1000) == kA, "A passes");
        expect(g.filter(kA | kBack, false, 1016) == kA, "A passes while Back is withheld");
    }
    if (failures) return 1;
    std::printf("combo gate: all checks passed\n");
    return 0;
}
