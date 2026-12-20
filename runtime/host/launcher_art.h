#pragma once
// Pictures and a font for the launcher (recomp-hub.toml [artwork.prepared]), made on the player's PC
// from the player's own disc by "TenchuZ --launcher-art". Nothing of them is part of a release.
#include "host/native_text.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tz::host::launcher_art {

// Writes logo.png (the title screen's logo), background.png (its picture) and menu.ttf (the
// letters of the game's menus) into the folder. read(path, bytes) reads a disc file. False, with
// the reason, when one of them could not be made.
bool write(const native_text::Atlas::ReadFile& read, const std::filesystem::path& folder, std::string& problem);

// A PNG file of the pixels: 4 channels (red, green, blue, alpha) or 3.
std::vector<uint8_t> png(int width, int height, int channels, const std::vector<uint8_t>& pixels);
// Cuts a 4-channel picture to its visible part.
void crop(int& width, int& height, std::vector<uint8_t>& rgba);
// A TrueType font whose outlines follow the letters' edges; empty without letters.
std::vector<uint8_t> font(const std::map<int, native_text::Atlas::Letter>& letters, float capHeight);

}  // namespace tz::host::launcher_art
