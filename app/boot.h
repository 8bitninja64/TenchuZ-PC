#pragma once
// First start and every start: choose the game (a disc image or an extracted folder),
// check that it is the supported Tenchu Z disc, and load a game module translated from
// it, building one from the disc when there is none (tools/make_module.ps1), as the NFL
// Blitz 2003 port does.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace tz {

class DiscImage;

struct GameSource {
    std::shared_ptr<DiscImage> disc;  // a disc image read in place, or
    std::filesystem::path folder;     // an extracted disc (development)
    std::vector<uint8_t> xex;         // default.xex
};

// Returns false when the player cancelled or the game cannot start (already reported).
bool prepareGame(int argc, wchar_t** argv, GameSource& source);

// TenchuZ --android-module [arm64-v8a|x86_64] [disc]: builds the Android APK's game module from the
// disc on this PC. Returns the process exit code.
int buildAndroidModule(int argc, wchar_t** argv);

// TenchuZ --prepare <disc>: RecompLauncher's setup step (recomplauncher.json). Builds the game code
// without a window or questions and prints "progress <0-1> <text>" lines. Returns the exit code.
int prepareForLauncher(int argc, wchar_t** argv);

// Recomp Hub's other steps, with the same arguments and output. None needs a window.
// TenchuZ --launcher-art <disc>: <user dir>/launcher/ logo, background and menu font, made from
// the player's disc (host/launcher_art.h), then launcher/ready.
int writeLauncherArt(int argc, wchar_t** argv);
// TenchuZ --compile-shaders <disc>: fills the shader cache before playing (gpu/d3d11/shader_cache.h).
int compileShaders(int argc, wchar_t** argv);

}  // namespace tz
