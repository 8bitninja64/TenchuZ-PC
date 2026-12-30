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
        Action,  // runs on A (a cheat action, Unlock All Missions)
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
    bool confirm = false;          // Kind::Action: A twice (it changes the save)
    // Kind::Action: the text shown after it ran (one of `results`, which the text atlas needs).
    std::function<std::string()> result;
    std::vector<std::string> results;
    bool resettable = true;  // Reset to Defaults sets it (not cheats, which are not settings)
    std::string disabledText;  // shown as the value while enabled() is false (else the value)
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
// The Xbox 360 game's picture and rules (setOriginalLookAndRules), applied and saved.
void restoreOriginal();

// A change waits for a restart (rows marked restart, the frame rate to or from 30, mods).
bool restartPending();
// Saves the settings and starts the game again (the updater's restart); false if it could not.
bool restartNow();
const char* restartLabel();
const char* restartHelp();
const char* restartConfirmHelp();
const char* confirmHelp();  // Kind::Action with confirm, after the first A

// Every text the menu can show (labels, values, help lines), for the text atlas.
std::vector<std::string> rowTexts();
std::vector<std::string> helpLines();

}  // namespace tz::host::recomp_options
