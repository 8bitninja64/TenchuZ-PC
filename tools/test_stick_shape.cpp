// shapeStick (runtime/host/stick_shape.h, issue #30): each stick's dead zone and sensitivity.
// The defaults (0%, 100%) must leave every value as it was.
#include "host/stick_shape.h"

#include <cstdio>
#include <cstdlib>

using tz::host::shapeStick;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static void shape(int x, int y, int dead, int sens, int& ox, int& oy) {
    int16_t sx = int16_t(x), sy = int16_t(y);
    shapeStick(sx, sy, dead, sens);
    ox = sx;
    oy = sy;
}

int main() {
    int x, y;
    bool same = true;  // defaults: every value unchanged
    for (int vx = -32768; vx <= 32767; vx += 257)
        for (int vy = -32768; vy <= 32767; vy += 4099) {
            shape(vx, vy, 0, 100, x, y);
            same &= x == vx && y == vy;
        }
    expect(same, "dead zone 0% and sensitivity 100% change nothing");

    shape(6000, 0, 20, 100, x, y);  // 18% tilt inside a 20% dead zone
    expect(x == 0 && y == 0, "tilt inside the dead zone reads centered");
    shape(32767, 0, 20, 100, x, y);
    expect(x == 32767 && y == 0, "full tilt stays full with a dead zone");
    shape(0, 19661, 20, 100, x, y);  // 60% -> (0.6 - 0.2) / 0.8 = 50%
    expect(x == 0 && std::abs(y - 16384) <= 2, "the rest of the range is stretched");
    shape(-16384, -16384, 0, 100, x, y);
    expect(x == -16384 && y == -16384, "diagonal unchanged at defaults");
    shape(-16384, -16384, 10, 100, x, y);
    expect(x == y && x < 0, "diagonals keep their direction");

    shape(16384, 0, 0, 150, x, y);  // 50% * 1.5 = 75%
    expect(std::abs(x - 24575) <= 2 && y == 0, "sensitivity scales the tilt");
    shape(32767, 0, 0, 200, x, y);
    expect(x == 32767, "sensitivity caps at full tilt");
    shape(23170, 23170, 0, 200, x, y);  // full diagonal stays on the circle
    expect(std::abs(x - 23170) <= 2 && std::abs(y - 23170) <= 2, "full diagonal capped on the circle");
    shape(32767, 0, 0, 50, x, y);
    expect(std::abs(x - 16384) <= 2, "50% sensitivity halves full tilt");
    shape(-32768, 0, 0, 100, x, y);
    expect(x == -32768, "-32768 passes at defaults");
    shape(-32768, 0, 0, 150, x, y);
    expect(x == -32767, "-32768 with sensitivity stays in range");

    if (failures) return 1;
    std::printf("Stick dead zone and sensitivity tests passed.\n");
    return 0;
}
