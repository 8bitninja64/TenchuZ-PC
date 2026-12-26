#pragma once
// The Esc menu's look, the same as Recomp Hub's for this game (recomp-hub.toml [theme] and
// [artwork.prepared]): its palette, and the logo and menu lettering of the player's own disc.
// The pictures are the ones "TenchuZ --launcher-art" makes in <user dir>/launcher; when they are
// missing the game makes them there itself, on a worker thread. Without them the menu keeps the
// system font and shows its name in letters.
#include <cstdint>
#include <vector>

namespace tz::host::menu_look {

// The palette Recomp Hub builds from primary #25394F and accent #D5B277 (square corners, a bar
// beside the chosen entry), as 0xRRGGBB.
constexpr uint32_t kBg = 0x0C1219, kSurface = 0x1A2026, kSurface2 = 0x282D34, kFocusSurface = 0x363D46;
constexpr uint32_t kText = 0xF3F5F8, kMuted = 0xAEB1B5, kAccent = 0xD5B277, kAccentFocus = 0xEFC785;
constexpr uint32_t kOnAccent = 0x10141C, kBorder = 0x3A4047, kOk = 0x5BD49A, kWarn = 0xF2C14E, kDanger = 0xFF8A80;

struct Art {
    std::vector<uint8_t> font;  // menu.ttf
    int logoWidth = 0, logoHeight = 0;
    std::vector<uint8_t> logo;  // RGBA
};

// Starts reading (or making) the pictures; safe to call again (it runs once).
void start();
// The pictures once they are read; null before that and when there are none.
const Art* art();

}  // namespace tz::host::menu_look
