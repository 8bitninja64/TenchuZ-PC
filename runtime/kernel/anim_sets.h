// Extra motion clips for a motion set (docs/ANIMATION_MODDING.md, "New clips").
//
// The game's .m parser fills its motion array in reverse (runtime id = count - 1 - file position), so
// motions PREPENDED to a set file get new ids above the old ones while every original id stays the
// same. An extension file (same format, same bone count) is merged in at load time: its motion j becomes
// runtime id baseCount + j. The .squ event table, looked up by runtime id, gets the extension's entries
// appended. Nothing on the disc changes: the merged files are written to the user folder and served
// in place of DATA/MOTION/<set>.m / .squ.
//
// The merge functions are plain C++ (tools/test_anim_sets.cpp tests them without the game).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "kernel/anim_packs.h"

namespace tz::animsets {

struct MotionFileInfo {
    uint16_t motions = 0;
    uint16_t bones = 0;
    std::vector<size_t> offsets;  // file offset of each motion (file order), plus the end
};

// Walks a .m file with bounds checks; nothing on failure (error says why).
std::optional<MotionFileInfo> inspect(const std::vector<uint8_t>& data, std::string* error);

// base + extension -> merged .m. Extension motion j gets runtime id base.motions + j.
// Fails on different bone counts or more than 65535 motions in all.
bool mergeMotions(const std::vector<uint8_t>& base, const std::vector<uint8_t>& extension,
                  std::vector<uint8_t>* out, std::string* error);

// Number of entries in a .squ table (up to its 0xFFFFFFFF end); nothing when malformed.
std::optional<size_t> eventEntries(const std::vector<uint8_t>& squ, std::string* error);

// base .squ (baseMotions entries) + extension .squ (extensionMotions entries, or empty = no events)
// -> merged table with baseMotions + extensionMotions entries.
bool mergeEvents(const std::vector<uint8_t>& base, size_t baseMotions, const std::vector<uint8_t>& extension,
                 size_t extensionMotions, std::vector<uint8_t>* out, std::string* error);

// Game side: the host file serving `discPath` (lower case, '/' separated, e.g. "data/motion/player.m")
// when an extension is active for that set. If a file mod replaces the set's .m or .squ, the merge
// builds on the mod's pair. Nothing: serve the file as usual.
std::optional<std::filesystem::path> redirect(const std::string& discPath);
std::string statusText();

// Active animation packs (anim_packs.h, mods/files/*/tzanim.json) under [mods] kill_animations: their
// clips are the player set's extension (TENCHU_ANIM_EXTRA, a developer switch, wins over them).
// Builds the merged set on first use; the variants carry the runtime ids their clips got.
const std::vector<animpacks::BuiltVariant>& packVariants();

}  // namespace tz::animsets
