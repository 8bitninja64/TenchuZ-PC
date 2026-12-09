// The game's own achievements, kept where RecompLauncher looks for them (Recomp Achievements).
#pragma once
#include <cstdint>
#include <filesystem>
#include <vector>

namespace tz::achievements {

// <user>/achievements/465307D7.toml: ReXGlue's unlock file, [unlocked.<id>] filetime = <FILETIME>.
std::filesystem::path unlockFile(const std::filesystem::path& userDirectory);

// Adds the ids not yet in the file, keeping the earlier unlock times. Returns how many were new.
int record(const std::filesystem::path& file, const std::vector<uint32_t>& ids);

}  // namespace tz::achievements
