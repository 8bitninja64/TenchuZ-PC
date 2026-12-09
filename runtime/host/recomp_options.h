#pragma once
// The recomp's settings as rows for the game's own Options menu (Options > Recomp Settings,
// kernel/native_options.cpp). A thin adapter: every row reads and writes the one Settings
// object (host/settings.h) that TenchuZ.ini and the F1/Esc menu use, and saves through
// saveSettings(). No second settings state. Host-only, no guest memory.
#include <functional>
#include <string>
#include <vector>

#include "host/settings.h"

namespace tz::host::recomp_options {

struct Item {
    enum class Kind {
        Toggle,  // two choices drawn like the game's own "On  Off" rows
        List,    // one value, changed with left/right
        Action,  // runs on A (Reset to Defaults)
    };
    std::string label;
    std::string help;     // at most two lines, separated by '\n'
    Kind kind = Kind::List;
    bool restart = false;  // applied when the game starts next
    std::vector<std::string> choices;
    // Index of the current value in choices (the nearest one for values set by hand).
    std::function<int(const Settings&)> current;
    // Writes choice `index` into the settings (no saving).
    std::function<void(Settings&, int)> set;
    // Optional: what else must happen after a change (audio volume, texture reload).
    std::function<void()> applied;
    // Optional: false while the row cannot change (multiplayer holds the frame rate).
    std::function<bool()> enabled;
    std::function<void()> action;  // Kind::Action
};

struct Category {
    std::string label;
    std::string help;
    std::vector<Item> items;
};

const std::vector<Category>& categories();
// The help text for the Recomp Settings entry itself.
const char* entryLabel();
const char* entryHelp();

// Choice `index` of the row (clamped): written, applied and saved. False when nothing changed.
bool choose(const Item& item, int index);
// Every row of every category back to the value of a new TenchuZ.ini, then saved.
void resetToDefaults();

// Every text the menu can show (labels, values, help lines), for the text atlas.
std::vector<std::string> rowTexts();
std::vector<std::string> helpLines();

}  // namespace tz::host::recomp_options
