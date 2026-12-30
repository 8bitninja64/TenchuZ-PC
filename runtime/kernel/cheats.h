#pragma once
// Trainer cheats (F1 > Cheats). Toggles act on the title's thread: applyFrame() runs once
// per frame from VdSwap and keeps poked values in place, and the overrides and mid-asm
// hooks of the cheats that change game code (kernel/cheats.cpp) check them. Actions
// (buttons) run at the next frame. The toggles are kept in [cheats] of TenchuZ.ini, where Recomp Hub
// changes them too. Multiplayer starts with every cheat off and changes made there are not kept.
// The control file's "cheat <id> on|off" command sets them in automated runs.
#include <string>

namespace tz::cheats {

struct Info {
    const char* id;    // short name for the control file
    const char* name;
    const char* help;
    bool action;  // a one-time action (button) rather than a toggle
};

int count();
const Info& info(int cheat);
int find(const std::string& id);  // -1 when unknown
bool enabled(int cheat);
// Toggles a cheat; for an action, asks for it to run at the next frame.
void set(int cheat, bool on);
// What the menus call: set(), and the toggle is kept in TenchuZ.ini for the next start.
void choose(int cheat, bool on);
// At the start of the game: switches on the toggles TenchuZ.ini keeps.
void loadSaved();
// The result of the last action (shown under the buttons).
std::string message();
// The title's thread, once per frame.
void applyFrame();

}  // namespace tz::cheats

namespace tz {
// A hit of a fight (0 to 1) for the camera shake ([extras] combat_shake; native_overrides.cpp).
void noteCombatHit(float power);
}  // namespace tz
