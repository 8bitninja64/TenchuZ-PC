// Build alongside runtime/host/settings.cpp in a dedicated scratch directory. Console gamma is off by
// default, turned off once in a v0.6.0 TenchuZ.ini, and a later choice of the player is kept.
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

int main(int argc, char** argv) {
    using namespace tz::host;
    const std::string mode = argc > 1 ? argv[1] : "new";
    const auto path = std::filesystem::path(settingsFilePath());
    // This test writes only beside its dedicated test executable.
    std::filesystem::remove(path);
    // The launcher's presets write settings_revision: it must not decide this.
    if (mode == "v060") { std::ofstream(path) << "[game]\nsettings_revision = 2\n\n[display]\nconsole_gamma = true\nvsync = false\n"; }
    if (mode == "chosen") { std::ofstream(path) << "[display]\nconsole_gamma = true\nconsole_gamma_revision = 1\n"; }
    check(settings().consoleGamma == (mode == "chosen"), "wrong console gamma after loading");
    check(!defaultSettings().consoleGamma, "console gamma is on by default");
    std::string text;
    {
        std::ifstream file(path);
        text.assign(std::istreambuf_iterator<char>(file), {});
    }
    check(text.find("console_gamma_revision = 1") != std::string::npos, "the marker was not saved");
    check(text.find(mode == "chosen" ? "console_gamma = true" : "console_gamma = false") != std::string::npos, "the file has the wrong value");
    check(mode != "v060" || text.find("vsync = false") != std::string::npos, "another setting changed");
    std::filesystem::remove(path);
    std::cout << "Console gamma default passed (" << mode << ")\n";
}
