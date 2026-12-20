// Build alongside runtime/host/settings.cpp in a dedicated scratch directory: the [cheats] section
// of TenchuZ.ini is read (an older file without it leaves every cheat off) and written back.
#include "host/settings.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

void check(bool ok, const char* message) {
    if (!ok) { std::cerr << message << '\n'; std::exit(1); }
}

int main() {
    using namespace tz::host;
    const auto path = std::filesystem::path(settingsFilePath());
    // This test writes only beside its dedicated test executable.
    { std::ofstream file(path); file << "[audio]\nvolume = 40\n\n[cheats]\n; kept\nhealth = true\nJump = false\nunknown = true\n"; }
    const auto& cheats = settings().cheats;
    check(cheats.count("health") && cheats.at("health"), "a cheat that is on was not read");
    check(!cheats.count("jump") || !cheats.at("jump"), "a cheat that is off was read as on");
    for (const auto& [id, on] : defaultSettings().cheats) check(!on, "a new TenchuZ.ini has a cheat on");
    check(defaultSettings().cheats.count("nude") && defaultSettings().cheats.size() == 17, "the default file lacks a cheat");
    editableSettings().cheats["health"] = false;
    editableSettings().cheats["guard"] = true;
    saveSettings();
    std::ifstream file(path);
    const std::string text((std::istreambuf_iterator<char>(file)), {});
    check(text.find("health = false") != std::string::npos, "a cheat turned off was not saved");
    check(text.find("guard = true") != std::string::npos, "a cheat turned on was not saved");
    check(text.find("; kept") != std::string::npos && text.find("volume = 40") != std::string::npos, "saving changed other lines");
    std::cout << "Cheat settings passed\n";
}
