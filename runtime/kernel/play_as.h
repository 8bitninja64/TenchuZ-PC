#pragma once
// Extras > Play as: the player's model is replaced by one of the game's own characters from
// DATA/MODEL/BIN/CHAR.bin (Rikimaru, mission targets, enemies, villagers). Nothing on the disc
// changes: the character's mesh is split into the player's part files (face, arms, torso,
// waist, legs; hair and hood get an empty mesh) on the player's skeleton, written once to
// mods/cache/play_as/<id>/, and served in place of the part files the game opens. The player's
// own animations drive it. The game reads the player's part files once per session (the first
// hideout or mission after a save is loaded) and keeps them in its resource cache, so the choice
// in effect is the one made before that first read; a later change needs a restart (issue #26).
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tz::playas {

struct Character {
    std::string id;     // CHAR.bin entry: EV00, TA03, EN11, NC02 ...
    std::string label;  // "Rikimaru", "Mission target 4" ...
};
const std::vector<Character>& characters();
std::string labelOf(const std::string& id);

// The host file to read for a game file (lower-case path below game:, '/' separated) while
// Play as is on; nothing for files it leaves alone or when the character cannot be built.
std::optional<std::filesystem::path> redirect(const std::string& discPath);

// True once the player's model was loaded with another choice than the current one.
bool restartNeeded();

// Builds the chosen character now (on a worker thread) so the next load does not wait.
void prepare();
struct Status {
    bool busy = false;
    std::string message;
    bool failed = false;
};
Status status();

}  // namespace tz::playas
