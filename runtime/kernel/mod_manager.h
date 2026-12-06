#pragma once
// File mods as the player sees them (Esc > Mods): every mod in mods/files (folders and zips),
// split into parts that can be switched on and off, the choices saved in mods/mods.ini.
// The game reads one fixed set of files per run: activeFiles() is built from the choices the
// first time a game file is opened, and changes made later apply at the next start.
#include "zip_mods.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace tz::mods {

struct Part {
    std::string key;    // stable id in mods.ini: "<root>|<group>"
    std::string label;  // "Player models (156 files)"
    size_t files = 0;
    bool enabled = true;
};

struct Mod {
    std::string name;  // folder name, or the zip's name without .zip
    std::string source;  // "folder" or "zip"
    bool enabled = true;
    std::string error;   // a zip that could not be installed
    std::string note;    // e.g. files another mod also changes
    std::vector<Part> parts;
};

// The game's own files (implemented by imports_io.cpp: the mounted disc or folder).
zipmods::GameAccess gameAccess();

// Lower-case disc path -> host file, for the parts that were on when the game started.
const std::map<std::string, std::filesystem::path>& activeFiles();

// The current catalog (scans mods/files the first time; zips are installed then).
std::vector<Mod> list();
// Scans mods/files again (after adding a zip). Installing a new zip can take seconds.
void rescan();
void setEnabled(const std::string& mod, bool enabled);
void setPartEnabled(const std::string& mod, const std::string& part, bool enabled);
// The choices differ from what the game loaded at start (a restart applies them).
bool restartNeeded();

// Copies a zip into mods/files (replacing one of the same name) and installs it. Runs on a
// worker thread; status() reports progress and the result.
void addZip(const std::string& source);
struct Status {
    bool busy = false;
    std::string message;  // last result ("Added ...", "Could not add ...")
    bool failed = false;
};
Status status();
// Shows a message on the Mods page (e.g. no file chooser could be opened).
void report(const std::string& message, bool failed);

// The part a disc path belongs to: "MOTION", "MODEL/FRONT", ... and its readable name.
std::string groupOf(const std::string& discPath);
std::string groupLabel(const std::string& group);

}  // namespace tz::mods
