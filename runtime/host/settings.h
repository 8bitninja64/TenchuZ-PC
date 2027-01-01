#pragma once
// User settings, read from TenchuZ.ini next to the executable (under RecompLauncher: its data
// folder; a mounted AppImage: the user folder), created with documented defaults on first run.
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include "host/language.h"

namespace tz {
// The data folder (also declared in kernel/kernel.h): RECOMPLAUNCHER_DATA, portable user/, or the
// per-user folder. Defined in host/settings.cpp.
std::filesystem::path userDataDirectory();
}  // namespace tz

namespace tz::host {

// [display] upscale_filter: how the game's picture is enlarged to a larger window.
enum class UpscaleFilter { Bicubic, Bilinear, Fsr };

struct Settings {
    int revision = 0;             // [game] settings_revision: one-time default changes (instance())
    // Display
    bool fullscreen = false;      // borderless fullscreen on the current monitor
    int windowWidth = 1280;
    int windowHeight = 720;
    bool vsync = true;
    float aspectRatio = 16.0f / 9.0f;  // picture shape, width / height (0 = auto: the monitor's; host/aspect.h)
    float resolutionScale = 1;    // internal resolution multiplier (0.5 = 360p, 0.75 = 540p, 1 = 720p, 1.5 = 1080p, 2 = 1440p, 3 = 4K)
    int anisotropy = 16;          // texture filtering, 1 = off
    int frameRateLimit = 60;      // 30 = original pacing, 0 = unlimited
    bool showFps = false;         // frame rate counter in the top left corner
    bool hdr = false;             // HDR10 output when Windows HDR is on for the monitor
    int hdrPeakNits = 0;          // brightest highlights (0 = the display's peak brightness)
    int hdrPaperWhiteNits = 0;    // mid tones and the menu (0 = Windows' SDR content brightness)
    int hdrHighlights = 100;      // highlight expansion of the 3D scene, percent (0 = none)
    UpscaleFilter upscaleFilter = UpscaleFilter::Bicubic;  // upscale_filter: bicubic (Catmull-Rom), bilinear or fsr
    int consoleGammaRevision = 0; // [display] console_gamma_revision: turned off once after v0.6.0 (instance())
    bool consoleGamma = false;    // apply the display ramp the game gives the video output (gpu::displayRamp)
    // Graphics: effects the original does not have, on the 3D scene only (post_effects.h)
    bool ambientOcclusion = false;  // screen-space ambient occlusion
    int aoStrength = 100;         // percent
    int aoRadius = 80;            // game units (about centimeters)
    bool indirectLight = false;   // experimental color bleeding with the ambient occlusion
    int sharpening = 0;           // contrast-adaptive sharpening, percent (0 = off)
    bool smaa = false;            // [graphics] post_antialiasing: SMAA on the scene before the HUD
    int msaa = 2;                 // samples of the title's 2x MSAA targets: 1 (off), 2, 4 or 8 (next start)
    int characterDetail = 0;      // percent, 0..100: relief on characters from their textures (shader_cache.h)
    bool smoothOutlines = false;  // round instead of angular characters (d3d11/round_outline.h)
    int realTimeLight = 0;        // [graphics] real_time_light: 0 off, 1 low, 2 high (d3d11/ray_light.h)
    int realTimeLightStrength = 60;  // percent
    int wetFloors = 0;            // percent, 0..100: level ground mirrors the picture (shader_cache.cpp kWet)
    int remasteredSurfaces = 0;   // percent, 0..100: fine wood, plaster and stone on the world (gpu/d3d11/surface_maps.h)
    bool smoothCutouts = false;   // cut-out edges (foliage, fences) smoothed over the MSAA samples
    bool smoothCaustics = false;  // water caustics fade from picture to picture (gpu/picture_fade.h)
    bool stableBloom = true;      // bloom from the 720p footprint at resolution scales above 1
    bool enhancedBlood = true;    // [extras] enhanced_blood (kernel/blood.cpp)
    bool bloodSplatter = true;    // [extras] blood_splatter (kernel/blood_splatter.cpp)
    bool bloodyFootprints = true;  // [extras] bloody_footprints (kernel/blood_splatter.cpp)
    bool bloodySword = true;       // [extras] bloody_sword (kernel/blood_sword.cpp)
    int sky = 0;                  // [weather] sky: host/weather.h Sky
    int weather = 0;              // [weather] weather: host/weather.h Kind
    int weatherAmount = 60;       // [weather] amount: of rain or snow, percent
    int weatherSound = 70;        // [weather] sound: how loud rain, wind and thunder are, percent
    int lightning = 70;           // [weather] lightning: how bright the flashes are, percent (0 = none)
    int shadowQuality = 1;        // [graphics] shadow_quality: 0 original, 1 high (as fine as the picture), 2 very high (4096)
    int shadowQualityRevision = 0; // [graphics] shadow_quality_revision: raised to high once (instance())
    int shadowDarkness = 70;      // [graphics] shadow_darkness: percent, 30 is the original's; not with quality original
    bool characterShadows = true; // the game's shadow maps (characters and objects on the ground)
    bool depthOfField = false;    // the game's depth of field (distant scenery slightly blurred); off: sharpest
    int depthOfFieldStrength = 100;  // percent, 0..100 (100 = the original), while depthOfField is on
    int bloomStrength = 100;      // percent, 0..150: the game's bloom and star glare
    int motionBlur = 100;         // percent, 0..100: the game's blur of earlier frames
    // Color & lighting ([color]): graded at presentation, on the 3D scene only (not the HUD)
    float exposure = 0.0f;        // stops, -2..2
    int temperature = 0;          // white balance, -100 (cool) .. 100 (warm)
    int tint = 0;                 // -100 (green) .. 100 (magenta)
    int contrast = 100;           // percent, 50..150, around mid grey
    int saturation = 100;         // percent, 0..200
    int vibrance = 0;             // percent, 0..100: saturates muted colors more than vivid ones
    int highlightRolloff = 0;     // percent, 0..100: bright light fades softly toward white (not with HDR)
    int haze = 0;                 // atmospheric haze, percent (0 = off)
    int hazeDistance = 6000;      // game units (about centimeters) at which the haze is 63% thick
    int hazeHeightFalloff = 0;    // percent, 0 (the same at every height) .. 100 (63% thinner every 3 m up)
    uint32_t hazeColor = 0x4A5C80;  // 0xRRGGBB
    int lightSources = 100;       // percent, 0..300: baked light of lanterns and lamps (light maps above
                                  // the moonlight level); rendered, not graded: shows as the game runs
    // Game
    std::string disc;             // the disc image chosen on the first start (UTF-8)
    GameLanguage language = GameLanguage::English;  // applied at the next start
    bool updateCheck = true;      // look for a newer release on GitHub at startup (F1 > Update)
    // Audio
    int volume = 100;             // master volume, percent
    bool mute = false;
    int speakers = 0;             // 0 auto (the device's own layout), 1 stereo, 2 5.1
    // Input
    float mouseSensitivity = 1.0f;
    bool invertMouseY = false;
    int rumble = 100;             // controller vibration strength, percent (0 = off)
    int buttonPrompts = 0;        // 0 auto (the controller in use), 1 Xbox, 2 PlayStation, 3 Nintendo
    // Each stick's dead zone (percent, 0-50, 0 = the game's own only) and sensitivity (percent,
    // 50-200, 100 = the original), host/stick_shape.h (issue #30).
    int leftStickDeadzone = 0;
    int rightStickDeadzone = 0;
    int leftStickSensitivity = 100;
    int rightStickSensitivity = 100;
    // Android's on-screen touch controls (android/.../TouchControls.java, host/touch_pad.h).
    int touchControls = 0;        // 0 auto (hidden once a controller is used), 1 on, 2 off
    int touchOpacity = 55;        // percent, 20-100
    // Multiplayer ([multiplayer], Esc > Multiplayer; net/config.h). Applied at the next start.
    bool multiplayer = false;     // System Link (LAN, VPN or Steam); the game then runs at 30 fps
    bool multiplayerSteam = false;  // network = steam: other players through the Steam client
    std::string multiplayerAddress = "auto";  // this PC's address for LAN/VPN play
    std::string onlineName;       // empty = the computer's user name
    bool steamFindable = true;    // Steam: players who know your friend code can find you

    bool texturePacks = true;     // [mods] replacement textures from mods/textures
    bool dumpTextures = false;    // [mods] write every new game texture to mods/dump/textures
    bool fileMods = true;         // [mods] game files replaced from mods/files/<mod>/ (next start)
    bool enemiesStayKnockedOut = true;  // [extras] enemies_stay_knocked_out (kernel/cheats.cpp)
    int impactFocus = 0;                // [extras] impact_focus, percent (host/impact_focus.h)
    int combatShake = 0;                // [extras] combat_shake, percent (host/combat_shake.h)
    bool ceilingNoTimeLimit = true;     // [extras] ceiling_no_time_limit (kernel/cheats.cpp)
    std::string playAs;           // [extras] play_as: a CHAR.bin character for the player model (kernel/play_as.h)
    // Trainer cheats to start with ([cheats]): the id of kernel/cheats.h -> on.
    std::map<std::string, bool> cheats;
    // Keyboard bindings: controller control -> key names ("w", "space", "mouse1", ...).
    std::map<std::string, std::string> keys;
    // Controller remapping: game control -> the physical button driving it (Xbox names).
    std::map<std::string, std::string> pad;
};

// Widest aspect_ratio accepted (three 16:9 monitors side by side).
constexpr float kMaxAspectRatio = 48.0f / 9.0f;
// "16:9", "21:9", "32:9", "auto" (0) or a number; false if the text is none of these.
bool parseAspectRatio(const std::string& text, float& aspect);
std::string aspectRatioText(float aspect);

// Any [color] setting away from neutral (the presentation then grades the scene).
bool colorGradingActive(const Settings& settings);
// Applies one TenchuZ.ini setting (as read from the file) to the live settings, unsaved
// (control file 'set'; values the file would reject are ignored the same way).
void applySetting(const std::string& section, const std::string& key, const std::string& value);

const Settings& settings();
// Captured before guest threads start; menu edits affect only the next launch.
uint32_t gameLanguage();
// The same settings for the F1 menu (command processor thread), and writing them
// back to TenchuZ.ini: changed values replace their lines, comments are kept.
Settings& editableSettings();
void saveSettings();
// The settings of the default TenchuZ.ini (what a new file holds); for "Reset to defaults".
Settings defaultSettings();
// The Xbox 360 game's picture and rules: every added effect and gameplay change off, the game's own
// effects on at full strength. Resolution, frame rate, controls, mods and cheats stay.
void setOriginalLookAndRules(Settings& settings);
// Restores the [keyboard] bindings of the default settings file.
void resetKeyboardDefaults();
// Restores the [controller] mapping of the default settings file (every button as itself).
void resetControllerDefaults();
std::string settingsFilePath();
// mods/ next to TenchuZ.ini: texture packs (mods/textures) and dumps (mods/dump).
std::filesystem::path modsDirectory();

// Multiplayer runs at 30 fps (every player alike); this is the limit the player chose,
// which TenchuZ.ini keeps meanwhile.
int chosenFrameRateLimit();

// The selected frame rate, capped to 30 during front-end screens and in-engine
// cutscenes whose scripts and animations advance once per frame.
int activeFrameRateLimit();
// Called by the front end's per-frame code.
void noteFrontEndFrame();
// Called only while the in-engine cutscene player has an active script.
void noteCutsceneFrame();

// Whether Windows HDR is on for the game window's monitor (the renderer updates it).
bool hdrAvailable();
void setHdrAvailable(bool available);
// What the HDR levels' "auto" (0) stands for on that monitor, in nits (the renderer updates it).
void setHdrAutoNits(int peak, int paperWhite);
int hdrAutoPeakNits();
int hdrAutoPaperWhiteNits();

}  // namespace tz::host
