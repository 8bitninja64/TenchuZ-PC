#include "host/settings.h"

#include "host/color_presets.h"
#include "host/portable_paths.h"

#include <windows.h>
#ifdef _WIN32
#include <shlobj.h>
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <tuple>
#include <vector>

namespace tz {

std::filesystem::path userDataDirectory() {
    // RecompLauncher (recomplauncher.json) passes the folder for everything the game writes:
    // saves, the player identity, built game code, caches, the log. It wins over
    // portable mode, as the launcher asks.
#ifdef _WIN32
    if (const wchar_t* data = _wgetenv(L"RECOMPLAUNCHER_DATA"); data && *data) return std::filesystem::path(data);
#else
    if (const char* data = getenv("RECOMPLAUNCHER_DATA"); data && *data) return std::filesystem::path(data);
    // Android: the app's own storage, set by app/main.cpp before anything runs.
    if (const char* data = getenv("TENCHU_USER_DIR"); data && *data) return std::filesystem::path(data);
#endif
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    const auto directory = std::filesystem::path(executable).parent_path();
    if (host::portableMode(directory)) return directory / "user";
#ifdef _WIN32
    wchar_t* appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) {
        std::filesystem::path result = std::filesystem::path(appData) / L"TenchuZRecomp";
        CoTaskMemFree(appData);
        return result;
    }
#else
    if (const char* data = getenv("XDG_DATA_HOME"); data && *data)
        return std::filesystem::path(data) / "TenchuZRecomp";
    if (const char* home = getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".local" / "share" / "TenchuZRecomp";
#endif
    return directory / "user";
}

}  // namespace tz

namespace tz::host {
namespace {

const char* kDefaultFile = R"(; Tenchu Z Recomp settings. Delete this file to restore the defaults.

[game]
; Your Tenchu Z (USA, Europe) disc image, chosen on the first start.
disc =
; Game text language: en, fr, de, es, it. Changes apply after restarting the game.
language = en
; Look for a newer release on GitHub when the game starts (F1 > Update installs it).
update_check = true
; Version of these defaults (updates change a default once, then keep your choice).
settings_revision = 2

[display]
; Borderless fullscreen (Alt+Enter or F11 toggles it while playing).
fullscreen = false
window_width = 1280
window_height = 720
vsync = true
; Picture shape: 16:9 (original), 21:9 or 32:9 for ultrawide monitors, or auto (the
; monitor's own shape). Wider shapes show more of the world at the sides; the HUD, menus
; and movies stay 16:9 in the middle. Applies at the next start.
aspect_ratio = 16:9
; Internal rendering resolution as a multiple of the original 1280x720
; (1 = 720p, 1.5 = 1080p, 2 = 1440p, 3 = 4K). Higher values need much more video memory.
; For weak integrated graphics: 0.75 = 540p, 0.5 = 360p (faster, softer picture).
resolution_scale = 1
; Anisotropic texture filtering: 1 (off), 2, 4, 8 or 16.
anisotropic_filtering = 16
; Frame rate limit. 30 is the original console pacing; higher values (60, 120,
; 144, 240, ...) or 0 for unlimited unlock it. Game speed does not change.
frame_rate_limit = 60
; Frame rate counter in the top left corner (also in the F1 menu).
show_fps = false
; HDR10 output on monitors with Windows HDR turned on: highlights are expanded up to
; hdr_peak_nits (0 = the display's own peak); mid tones and the F1 menu sit at
; hdr_paper_white_nits (0 = Windows' "SDR content brightness").
hdr = false
hdr_peak_nits = 0
hdr_paper_white_nits = 0
; How strongly highlights of the 3D scene are expanded, in percent (0 = none: the SDR
; look at paper white; above 100 brightens mid tones too). The HUD stays at paper white.
hdr_highlights = 100
; Filter that enlarges the game image to a larger window: bicubic (sharper), bilinear or fsr
; (AMD FSR 1: clean edges and sharpening on the 3D scene, meant for a resolution_scale below
; the window size; the HUD, menus and movies stay bicubic).
; An internal resolution above the window size is always averaged down (no shimmer).
upscale_filter = bicubic
; The brightness curve the game sets for the console's video output (dark areas a little
; brighter, as on a TV with a console, but black turns grey on a PC display). Off by default.
console_gamma = false
; Internal: v0.6.0 had console_gamma on by default; it is turned off once, then your choice is kept.
console_gamma_revision = 1

[graphics]
; Ambient occlusion: soft shadows in corners, under eaves and around objects standing on
; the ground, from the depth of the 3D scene (the HUD is not affected). Strength in
; percent, radius in game units (about centimeters).
ambient_occlusion = false
ao_strength = 100
ao_radius = 80
; Experimental, with ambient occlusion: light bounced off nearby surfaces tints what
; faces them (color bleeding near bright walls and lanterns).
indirect_light = false
; Smooths the remaining jagged edges of the finished 3D scene (the HUD is not affected): off
; or smaa. Works alone or on top of msaa; may soften fine texture detail a little.
post_antialiasing = off
; Contrast-adaptive sharpening of the 3D scene in percent (0 = off).
sharpening = 0
; At resolution_scale 2 and above, bloom samples the scene averaged to 720p like the
; original, instead of sparkling on small highlights.
stable_bloom = true
; Shadows that characters and objects cast on the ground. false: faster on integrated
; graphics (about 15-25%), no character shadows.
character_shadows = true
; Detail of those shadows: original (as on the Xbox 360: 1024 x 1024, more with resolution_scale,
; faint and a little beside the feet), high (as fine as the picture) or very_high (4096, about 200 MB of video memory);
; the last two meet the feet and use shadow_darkness. Applies at the next start.
shadow_quality = high
shadow_quality_revision = 1
; How dark they are in percent (30 to 90; the original's are 30). Not with shadow_quality = original.
shadow_darkness = 70
; The game's depth of field: true blurs distant scenery slightly, as on the Xbox 360.
; false (the default) keeps the whole scene sharp.
depth_of_field = false
; How strong it is while on, in percent (100 = the original).
depth_of_field_strength = 100
; The game's bloom and star glare around bright light, in percent (0 = none, 100 = the original,
; up to 150).
bloom_strength = 100
; The game's motion blur (kills and other effects mix in the frame before), in percent (0 = none,
; 100 = the original).
motion_blur = 100
; Multisample anti-aliasing of the 3D scene: 1 (off: fastest, for integrated graphics),
; 2 (the original), 4 or 8 samples. Applied at the next start; more samples need more video
; memory (at most 4 from resolution_scale 3).
msaa = 2
; Smooths the edges of cut-out surfaces (leaves, fences, cloth), which anti-aliasing alone leaves
; jagged. Needs msaa 2 or more; best with 4 or 8.
smooth_cutouts = false
; Surface detail on characters in percent (0 = off, the original): folds, weave and armor catch the
; light, worked out from the existing textures.
character_detail = 0
; Smoother character outlines: heads, shoulders and limbs are round instead of angular (false = the original).
smooth_outlines = false
; Remastered surfaces in percent (0 = off, the original): wood, plaster, stone and earth get fine grain,
; relief and shine that answer to the lanterns. Made by this port; the game's textures stay.
remastered_surfaces = 0
; Wet floors in percent (0 = off, the original): floors and ground look wet and mirror what stands on them,
; with puddles on stone and earth.
wet_floors = 0
; Light and shadows worked out in real time: lanterns, lamps and fires light the stage and the characters, who cast
; soft shadows in their light. off (the original), low, or high (light also bounces off walls; for strong
; graphics cards: integrated ones drop to a third of their speed).
real_time_light = off
; How strong it is, in percent.
real_time_light_strength = 60
; Water caustics (the moving light on walls near water) fade from picture to picture instead of
; switching 30 times a second or slower. Shows above 30 fps.
smooth_caustics = false

[weather]
; Skies and weather made by this port, for the picture and the sound only (guards see and hear as always).
; sky: original, starry, full_moon or stormy (with lightning).
sky = original
; weather: none, rain, snow or storm (rain with lightning and thunder). Indoors stays dry.
weather = none
; How much rain or snow falls, in percent (10 to 100).
amount = 60
; How bright lightning flashes are, in percent. 0 = no lightning (if flashing light is a problem for you).
lightning = 70
; How loud rain, wind and thunder are, in percent.
sound = 70

[color]
; Color and lighting of the 3D scene (the HUD and menus are not affected); F1 > Color has
; presets. Exposure in stops (-2..2); white balance temperature (-100 cool .. 100 warm) and
; tint (-100 green .. 100 magenta); contrast and saturation in percent; vibrance (0..100)
; saturates muted colors more than vivid ones.
exposure = 0
temperature = 0
tint = 0
contrast = 100
saturation = 100
vibrance = 0
; Highlight roll-off in percent (0 = off, the original): bright light fades softly toward white
; instead of clipping. Not used with HDR output, which has room for highlights.
highlight_rolloff = 0
; Atmospheric haze: distant scenery fades into haze_color (#RRGGBB). haze is its strength in
; percent (0 = off), haze_distance the distance in game units (about centimeters) at which
; it is 63% thick.
haze = 0
haze_distance = 6000
haze_color = #4A5C80
; Keeps the haze near the ground the stage starts on: 0 = the same at every height, 100 = it
; thins out within a few meters and leaves roofs and the sky clear.
haze_height_falloff = 0
; Light sources: brightness of the light that lanterns, candles and lamps cast on walls and
; floors, in percent (0 = their light off, 100 = the original, up to 300).
light_sources = 100

[audio]
; Master volume in percent, and mute.
volume = 100
mute = false
; The game mixes its sound in 5.1. speakers: auto (what the sound device is set to), stereo, or 5.1
; (always six channels: for virtual surround on headphones).
speakers = auto

[multiplayer]
; System Link play with other PCs (Esc > Multiplayer). Changes apply at the next start.
; While it is on the game runs at 30 fps, like every other player.
enabled = false
; lan: players on this network or a VPN (Tailscale, ZeroTier, ...); steam: Steam friends,
; through the Steam client (it must be running).
network = lan
; This PC's address for lan: auto, or one of its IPv4 addresses.
address = auto
; The name other players see (at most 15 letters, digits, spaces, _ - .). Empty = your user name.
name =
; steam: players who know your friend code can find you (friends always can).
steam_findable = true

[mods]
; Texture packs: DDS files named like the dumped textures, anywhere in mods/textures next to
; this file. Changes there apply with Esc > Mods > Reload texture packs.
texture_packs = true
; Writes every texture the game loads, once, to mods/dump/textures (for making packs).
dump_textures = false
; File mods: mods/files/<mod name>/ holds files laid out like the disc (DATA/MODEL/...); each
; replaces the game's file of the same path. Applied at the next start.
file_mods = true

[extras]
; Enemies you knock out stay unconscious until another enemy wakes them. false = as in the
; original, they also wake on their own after about three minutes, or when you stand on them.
enemies_stay_knocked_out = true
; Hang from ceilings (the Ceiling skill) for as long as you hold on. false = as in the original,
; your ninja lets go after 10, 30 or 90 seconds (Ceiling 1, 2, 3).
ceiling_no_time_limit = true
; More and redder blood, longer sprays, and pools of blood that stay as long as the bodies.
; false: the original's.
enhanced_blood = true
; Hits and kills leave splatters of blood on walls and on the ground. false: the original's (none).
blood_splatter = true
; Your ninja leaves bloody footprints for some steps after walking through blood. They fade within
; 20 seconds. false: the original's (none).
bloody_footprints = true
; A killing blow leaves blood on your ninja's sword, and the swing that ends the move throws it off
; as drops. false: the original (the blade stays clean).
bloody_sword = true
; Camera shake when a fight lands a hit, in percent (0 = off, the original: it has none).
; Only the picture moves: aiming, timing and guards are not affected.
combat_shake = 0
; Impact focus in percent (0 = off, the original): when a fight lands a hit, the picture pulls
; towards your ninja for a fifth of a second. The game does not slow down.
impact_focus = 0
; Play as one of the game's own characters (Esc > Extras): EV00 = Rikimaru, EV02, EV01,
; TA00-TA12 (mission targets), EN00-EN16 (enemies), NC00-NC05 (villagers), except TA01, TA09
; and EN15 (not built on the player's skeleton). Empty = off.
; Applies the next time the player model loads (hideout, mission).
play_as =

[cheats]
; Trainer cheats, as in Esc > Cheats. Multiplayer starts with all of them off.
; no damage from attacks or poison
health = false
; any hit by you kills
onehit = false
; guards never see you
invisible = false
; enemies hear no noise
silent = false
; using an item does not use it up
items = false
; poison wears off at once
poison = false
; blocking never breaks your guard
guard = false
; jumps go twice as high
jump = false
; you run 75% faster
run = false
; falls are half as fast, for everyone
gravity = false
; the grappling hook pulls twice as fast
zip = false
; the grappling hook reaches twice as far
grapple = false
; no stagger after a high landing
landing = false
; buying costs nothing
shopping = false
; every mission ends with the top score
rank = false
; detections do not count against your score
stealth = false
; the ninja's outfit is hidden
nude = false

[input]
mouse_sensitivity = 1.0
invert_mouse_y = false
; Controller vibration strength in percent (0 = off).
rumble = 100
; Buttons shown in the game's hints and tutorials: auto (the controller in use), xbox,
; playstation or nintendo.
button_prompts = auto
; Each stick's own dead zone (percent, 0-50; 0 = the game's own only) and sensitivity
; (percent, 50-200; 100 = the original). Also for the touch sticks on Android.
left_stick_deadzone = 0
left_stick_sensitivity = 100
right_stick_deadzone = 0
right_stick_sensitivity = 100
; Android only: on-screen touch controls. auto = shown until a controller is used (back on the
; next touch), on, off. touch_opacity = how visible they are, in percent (20-100).
touch_controls = auto
touch_opacity = 55

; Controller buttons: each game control (left) is driven by the controller button on
; the right, named by position on an Xbox pad: a, b, x, y, lb, rb, lt, rt, start, back,
; ls, rs (stick clicks), dpad_up, dpad_down, dpad_left, dpad_right. The F1 menu edits them.
[controller]
a = a
b = b
x = x
y = y
lb = lb
rb = rb
lt = lt
rt = rt
start = start
back = back
ls = ls
rs = rs
dpad_up = dpad_up
dpad_down = dpad_down
dpad_left = dpad_left
dpad_right = dpad_right

; Keyboard and mouse bindings for controller 1. Keys: a-z, 0-9, space, enter,
; escape, tab, shift, ctrl, alt, up, down, left, right, f1-f12, mouse1-mouse5.
; Several keys can be listed separated by spaces. The mouse moves the camera
; (right stick); click the window to capture the cursor, Escape releases it.
[keyboard]
move_up = w
move_down = s
move_left = a
move_right = d
walk = alt
a = space
b = c
x = mouse1
y = mouse2
lb = q
rb = e
lt = f
rt = r
start = enter p
back = tab
dpad_up = up 1
dpad_down = down 2
dpad_left = left 3
dpad_right = right 4
ls = z
rs = mouse3 v
)";

std::filesystem::path settingsPath();
}  // namespace

std::filesystem::path modsDirectory() { return settingsPath().parent_path() / "mods"; }

namespace {
// TenchuZ.ini (and mods/ beside it) live next to the executable, except where that folder is not the
// player's: under RecompLauncher everything the game writes goes to its data folder
// (RECOMPLAUNCHER_DATA, the user folder), and a mounted AppImage is read-only (the user folder).
std::filesystem::path settingsPath() {
    static const std::filesystem::path path = [] {
#ifdef _WIN32
        if (const wchar_t* data = _wgetenv(L"RECOMPLAUNCHER_DATA"); data && *data)
            return userDataDirectory() / "TenchuZ.ini";
#elif !defined(__ANDROID__)
        if (const char* data = getenv("RECOMPLAUNCHER_DATA"); data && *data) return userDataDirectory() / "TenchuZ.ini";
        if (const char* image = getenv("APPIMAGE"); image && *image) return userDataDirectory() / "TenchuZ.ini";
#endif
        wchar_t executable[MAX_PATH]{};
        GetModuleFileNameW(nullptr, executable, MAX_PATH);
        return std::filesystem::path(executable).parent_path() / "TenchuZ.ini";
    }();
    static const bool made = [] {
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        return true;
    }();
    (void)made;
    return path;
}

std::string trim(const std::string& text) {
    const size_t first = text.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

// A setting line without its comment: comments are whole lines starting with ';' or '#'
// (values such as paths may contain ';').
std::string content(const std::string& line) {
    const std::string text = trim(line);
    return !text.empty() && (text.front() == ';' || text.front() == '#') ? std::string() : text;
}

bool parseBool(const std::string& value) { return value == "true" || value == "1" || value == "yes" || value == "on"; }

// A value where 0 (or less) means automatic, else clamped to [low, high].
int automatic(int value, int low, int high) { return value <= 0 ? 0 : std::clamp(value, low, high); }

void apply(Settings& settings, const std::string& section, const std::string& key, const std::string& value) {
    try {
        if (section == "game") {
            if (key == "disc") settings.disc = value;
            else if (key == "language") parseGameLanguage(value, settings.language);
            else if (key == "update_check") settings.updateCheck = parseBool(value);
            else if (key == "settings_revision") settings.revision = std::stoi(value);
        } else if (section == "display") {
            if (key == "fullscreen") settings.fullscreen = parseBool(value);
            else if (key == "window_width") settings.windowWidth = (std::max)(320, std::stoi(value));
            else if (key == "window_height") settings.windowHeight = (std::max)(180, std::stoi(value));
            else if (key == "vsync") settings.vsync = parseBool(value);
            else if (key == "aspect_ratio") parseAspectRatio(value, settings.aspectRatio);
            else if (key == "resolution_scale") settings.resolutionScale = std::clamp(std::stof(value), 0.5f, 4.0f);
            else if (key == "anisotropic_filtering") settings.anisotropy = std::clamp(std::stoi(value), 1, 16);
            else if (key == "frame_rate_limit") settings.frameRateLimit = (std::max)(0, std::stoi(value));
            else if (key == "show_fps") settings.showFps = parseBool(value);
            else if (key == "hdr") settings.hdr = parseBool(value);
            else if (key == "hdr_peak_nits") settings.hdrPeakNits = automatic(std::stoi(value), 80, 10000);
            else if (key == "hdr_paper_white_nits") settings.hdrPaperWhiteNits = automatic(std::stoi(value), 80, 1000);
            else if (key == "hdr_highlights") settings.hdrHighlights = std::clamp(std::stoi(value), 0, 200);
            else if (key == "upscale_filter")
                settings.upscaleFilter = value == "bilinear" ? UpscaleFilter::Bilinear
                                         : value == "fsr"    ? UpscaleFilter::Fsr
                                                             : UpscaleFilter::Bicubic;
            else if (key == "console_gamma") settings.consoleGamma = parseBool(value);
            else if (key == "console_gamma_revision") settings.consoleGammaRevision = std::stoi(value);
        } else if (section == "graphics") {
            if (key == "ambient_occlusion") settings.ambientOcclusion = parseBool(value);
            else if (key == "ao_strength") settings.aoStrength = std::clamp(std::stoi(value), 0, 200);
            else if (key == "ao_radius") settings.aoRadius = std::clamp(std::stoi(value), 10, 400);
            else if (key == "indirect_light") settings.indirectLight = parseBool(value);
            else if (key == "post_antialiasing") settings.smaa = value == "smaa";
            else if (key == "sharpening") settings.sharpening = std::clamp(std::stoi(value), 0, 100);
            else if (key == "stable_bloom") settings.stableBloom = parseBool(value);
            else if (key == "shadow_quality") settings.shadowQuality = value == "very_high" ? 2 : value == "high" ? 1 : 0;
            else if (key == "shadow_quality_revision") settings.shadowQualityRevision = std::stoi(value);
            else if (key == "shadow_darkness") settings.shadowDarkness = std::clamp(std::stoi(value), 30, 90);
            else if (key == "character_shadows") settings.characterShadows = parseBool(value);
            else if (key == "depth_of_field") settings.depthOfField = parseBool(value);
            else if (key == "depth_of_field_strength") settings.depthOfFieldStrength = std::clamp(std::stoi(value), 0, 100);
            else if (key == "bloom_strength") settings.bloomStrength = std::clamp(std::stoi(value), 0, 150);
            else if (key == "motion_blur") settings.motionBlur = std::clamp(std::stoi(value), 0, 100);
            else if (key == "character_detail") settings.characterDetail = std::clamp(std::stoi(value), 0, 100);
            else if (key == "smooth_outlines") settings.smoothOutlines = parseBool(value);
            else if (key == "real_time_light") settings.realTimeLight = value == "high" ? 2 : value == "low" ? 1 : 0;
            else if (key == "real_time_light_strength") settings.realTimeLightStrength = std::clamp(std::stoi(value), 10, 100);
            else if (key == "wet_floors") settings.wetFloors = std::clamp(std::stoi(value), 0, 100);
            else if (key == "remastered_surfaces") settings.remasteredSurfaces = std::clamp(std::stoi(value), 0, 100);
            else if (key == "smooth_cutouts") settings.smoothCutouts = parseBool(value);
            else if (key == "smooth_caustics") settings.smoothCaustics = parseBool(value);
            else if (key == "msaa") {
                const int samples = std::stoi(value);
                settings.msaa = samples >= 8 ? 8 : samples >= 4 ? 4 : samples >= 2 ? 2 : 1;
            }
        } else if (section == "weather") {
            if (key == "sky") settings.sky = value == "starry" ? 1 : value == "full_moon" ? 2 : value == "stormy" ? 3 : 0;
            else if (key == "weather") settings.weather = value == "rain" ? 1 : value == "snow" ? 2 : value == "storm" ? 3 : 0;
            else if (key == "amount") settings.weatherAmount = std::clamp(std::stoi(value), 10, 100);
            else if (key == "sound") settings.weatherSound = std::clamp(std::stoi(value), 0, 100);
            else if (key == "lightning") settings.lightning = std::clamp(std::stoi(value), 0, 100);
        } else if (section == "color") {
            if (key == "exposure") settings.exposure = std::clamp(std::stof(value), -2.0f, 2.0f);
            else if (key == "temperature") settings.temperature = std::clamp(std::stoi(value), -100, 100);
            else if (key == "tint") settings.tint = std::clamp(std::stoi(value), -100, 100);
            else if (key == "contrast") settings.contrast = std::clamp(std::stoi(value), 50, 150);
            else if (key == "saturation") settings.saturation = std::clamp(std::stoi(value), 0, 200);
            else if (key == "vibrance") settings.vibrance = std::clamp(std::stoi(value), 0, 100);
            else if (key == "highlight_rolloff") settings.highlightRolloff = std::clamp(std::stoi(value), 0, 100);
            else if (key == "haze") settings.haze = std::clamp(std::stoi(value), 0, 100);
            else if (key == "light_sources") settings.lightSources = std::clamp(std::stoi(value), 0, 300);
            else if (key == "haze_distance") settings.hazeDistance = std::clamp(std::stoi(value), 500, 50000);
            else if (key == "haze_height_falloff") settings.hazeHeightFalloff = std::clamp(std::stoi(value), 0, 100);
            else if (key == "haze_color") {
                const std::string hex = !value.empty() && value.front() == '#' ? value.substr(1) : value;
                if (hex.size() == 6) settings.hazeColor = uint32_t(std::stoul(hex, nullptr, 16)) & 0xFFFFFF;
            }
        } else if (section == "audio") {
            if (key == "volume") settings.volume = std::clamp(std::stoi(value), 0, 100);
            else if (key == "mute") settings.mute = parseBool(value);
            else if (key == "speakers") settings.speakers = value == "stereo" ? 1 : value == "5.1" ? 2 : 0;
        } else if (section == "input") {
            if (key == "mouse_sensitivity") settings.mouseSensitivity = std::stof(value);
            else if (key == "invert_mouse_y") settings.invertMouseY = parseBool(value);
            else if (key == "rumble") settings.rumble = std::clamp(std::stoi(value), 0, 100);
            else if (key == "button_prompts")
                settings.buttonPrompts = value == "xbox" ? 1 : value == "playstation" ? 2 : value == "nintendo" ? 3 : 0;
            else if (key == "left_stick_deadzone") settings.leftStickDeadzone = std::clamp(std::stoi(value), 0, 50);
            else if (key == "right_stick_deadzone") settings.rightStickDeadzone = std::clamp(std::stoi(value), 0, 50);
            else if (key == "left_stick_sensitivity")
                settings.leftStickSensitivity = std::clamp(std::stoi(value), 50, 200);
            else if (key == "right_stick_sensitivity")
                settings.rightStickSensitivity = std::clamp(std::stoi(value), 50, 200);
            else if (key == "touch_controls") settings.touchControls = value == "on" ? 1 : value == "off" ? 2 : 0;
            else if (key == "touch_opacity") settings.touchOpacity = std::clamp(std::stoi(value), 20, 100);
        } else if (section == "multiplayer") {
            if (key == "enabled") settings.multiplayer = parseBool(value);
            else if (key == "network") settings.multiplayerSteam = value == "steam";
            else if (key == "address") settings.multiplayerAddress = value.empty() ? "auto" : value;
            else if (key == "name") settings.onlineName = value;
            else if (key == "steam_findable") settings.steamFindable = parseBool(value);
        } else if (section == "mods") {
            if (key == "texture_packs") settings.texturePacks = parseBool(value);
            else if (key == "dump_textures") settings.dumpTextures = parseBool(value);
            else if (key == "file_mods") settings.fileMods = parseBool(value);
        } else if (section == "extras") {
            if (key == "play_as") settings.playAs = value;
            else if (key == "enemies_stay_knocked_out") settings.enemiesStayKnockedOut = parseBool(value);
            else if (key == "ceiling_no_time_limit") settings.ceilingNoTimeLimit = parseBool(value);
            else if (key == "enhanced_blood") settings.enhancedBlood = parseBool(value);
            else if (key == "blood_splatter") settings.bloodSplatter = parseBool(value);
            else if (key == "impact_focus") settings.impactFocus = std::clamp(std::stoi(value), 0, 100);
            else if (key == "combat_shake") settings.combatShake = std::clamp(std::stoi(value), 0, 100);
            else if (key == "bloody_footprints") settings.bloodyFootprints = parseBool(value);
            else if (key == "bloody_sword") settings.bloodySword = parseBool(value);
        } else if (section == "cheats") {
            settings.cheats[key] = parseBool(value);
        } else if (section == "keyboard") {
            settings.keys[key] = value;
        } else if (section == "controller") {
            settings.pad[key] = value;
        }
    } catch (...) {
        // Malformed values keep their defaults.
    }
}

void parse(Settings& settings, std::istream& input) {
    std::string line, section;
    while (std::getline(input, line)) {
        line = content(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        std::string key = trim(line.substr(0, equals));
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        apply(settings, section, key, trim(line.substr(equals + 1)));
    }
}


// Set when instance() changed an older TenchuZ.ini's values (settings_revision).
std::atomic<bool> migrated{false};

// The frame rate limit from TenchuZ.ini, kept when a test or multiplayer overrides it.
int chosenRate = 60;
bool rateOverridden = false;

Settings& instance() {
    static Settings instance = [] {
        Settings result;
        std::istringstream defaults(kDefaultFile);
        parse(result, defaults);
        const auto path = settingsPath();
        if (std::ifstream file{path}) {
            result.revision = 0;  // a file without settings_revision predates revision 1
            result.consoleGammaRevision = 0;
            result.shadowQualityRevision = 0;
            parse(result, file);
            // Revision 2 (v0.4.3): depth of field off by default, for the sharpest picture. Files
            // written by earlier versions all said true (the old default), so turn it off once.
            if (result.revision < 2) {
                result.depthOfField = false;
                result.revision = 2;
                migrated = true;
            }
            // v0.6.0 had the console's brightness curve on by default: black looked grey on PC displays.
            // Its own marker, because the launcher's graphics presets write settings_revision.
            if (result.consoleGammaRevision < 1) {
                result.consoleGamma = false;
                result.consoleGammaRevision = 1;
                migrated = true;
            }
            // Shadows that begin at the feet need the finer map; files from before all say original.
            if (result.shadowQualityRevision < 1) {
                result.shadowQuality = (std::max)(result.shadowQuality, 1);
                result.shadowQualityRevision = 1;
                migrated = true;
            }
        } else {
            std::ofstream out(path, std::ios::binary);
            out << kDefaultFile;
        }
        // TENCHU_RESOLUTION_SCALE overrides the file (testing).
        char value[16]{};
        if (GetEnvironmentVariableA("TENCHU_RESOLUTION_SCALE", value, sizeof(value)))
            apply(result, "display", "resolution_scale", value);
        chosenRate = result.frameRateLimit;
        if (GetEnvironmentVariableA("TENCHU_FRAME_RATE", value, sizeof(value)))
            apply(result, "display", "frame_rate_limit", value);
        // Multiplayer: every player at the original 30 fps (the launcher sets it as well).
        char link[8]{};
        const bool launcher = GetEnvironmentVariableA("TENCHU_SYSTEM_LINK", link, sizeof(link)) != 0;
        if (launcher ? std::string(link) == "1" : result.multiplayer) result.frameRateLimit = 30;
        rateOverridden = result.frameRateLimit != chosenRate;
        return result;
    }();
    // Persist a migration at once (outside the initializer: saveSettings calls instance()), so a
    // later edit by hand or by a launcher is not migrated again.
    if (migrated.exchange(false)) saveSettings();
    return instance;
}

std::string text(bool value) { return value ? "true" : "false"; }

}  // namespace

const Settings& settings() { return instance(); }
uint32_t gameLanguage() {
    static const uint32_t language = uint32_t(instance().language);
    return language;
}
Settings& editableSettings() { return instance(); }
int chosenFrameRateLimit() {
    instance();
    return rateOverridden ? chosenRate : instance().frameRateLimit;
}
void applySetting(const std::string& section, const std::string& key, const std::string& value) {
    apply(instance(), section, key, value);
}
bool colorGradingActive(const Settings& s) {
    return s.exposure != 0.0f || s.temperature != 0 || s.tint != 0 || s.contrast != 100 ||
           s.saturation != 100 || s.vibrance != 0 || s.highlightRolloff != 0 || s.haze != 0;
}
std::string settingsFilePath() {
    const std::u8string text = settingsPath().u8string();
    return std::string(text.begin(), text.end());
}

namespace {
std::atomic<int64_t> frontEndFrameAt{INT64_MIN / 2};  // steady clock, ms
std::atomic<int64_t> cutsceneFrameAt{INT64_MIN / 2};
int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
}  // namespace

void noteFrontEndFrame() { frontEndFrameAt.store(nowMs(), std::memory_order_relaxed); }
void noteCutsceneFrame() { cutsceneFrameAt.store(nowMs(), std::memory_order_relaxed); }

namespace {
std::atomic<bool> hdrDisplay{false};
std::atomic<int> hdrAutoPeak{1000}, hdrAutoPaperWhite{200};
}
bool hdrAvailable() { return hdrDisplay.load(std::memory_order_relaxed); }
void setHdrAvailable(bool available) { hdrDisplay.store(available, std::memory_order_relaxed); }
void setHdrAutoNits(int peak, int paperWhite) {
    hdrAutoPeak.store(peak, std::memory_order_relaxed);
    hdrAutoPaperWhite.store(paperWhite, std::memory_order_relaxed);
}
int hdrAutoPeakNits() { return hdrAutoPeak.load(std::memory_order_relaxed); }
int hdrAutoPaperWhiteNits() { return hdrAutoPaperWhite.load(std::memory_order_relaxed); }

int activeFrameRateLimit() {
    const int limit = settings().frameRateLimit;
    // TENCHU_FRONTEND_UNCAPPED: no cap (testing).
    static const bool uncapped = GetEnvironmentVariableA("TENCHU_FRONTEND_UNCAPPED", nullptr, 0) != 0;
    static const bool cutsceneUncapped = GetEnvironmentVariableA("TENCHU_CUTSCENE_UNCAPPED", nullptr, 0) != 0;
    const int64_t now = nowMs();
    const bool originalRateScene =
        (!uncapped && now - frontEndFrameAt.load(std::memory_order_relaxed) < 250) ||
        (!cutsceneUncapped && now - cutsceneFrameAt.load(std::memory_order_relaxed) < 250);
    if ((limit <= 0 || limit > 30) && originalRateScene)
        return 30;
    return limit;
}

Settings defaultSettings() {
    Settings defaults;
    std::istringstream file(kDefaultFile);
    parse(defaults, file);
    return defaults;
}

void setOriginalLookAndRules(Settings& s) {
    s.ambientOcclusion = s.indirectLight = s.smoothCutouts = s.smoothCaustics = false;
    s.sharpening = s.hazeHeightFalloff = 0;
    s.smaa = false;
    if (s.upscaleFilter == UpscaleFilter::Fsr) s.upscaleFilter = UpscaleFilter::Bicubic;  // FSR sharpens
    s.msaa = 2;
    s.characterShadows = s.depthOfField = true;
    s.stableBloom = true;  // above 720p it keeps the original's bloom
    s.depthOfFieldStrength = s.bloomStrength = s.motionBlur = 100;
    applyPreset(s, kColorPresets[0]);
    s.lightSources = 100;
    s.shadowDarkness = 30;
    s.sky = s.weather = 0;
    s.smoothOutlines = false;
    s.realTimeLight = s.remasteredSurfaces = s.wetFloors = s.characterDetail = s.shadowQuality = s.combatShake = s.impactFocus = 0;
    s.enhancedBlood = s.bloodSplatter = s.bloodyFootprints = s.bloodySword = false;
    s.enemiesStayKnockedOut = s.ceilingNoTimeLimit = false;
    s.playAs.clear();
}

void resetKeyboardDefaults() {
    Settings defaults;
    std::istringstream file(kDefaultFile);
    parse(defaults, file);
    instance().keys = defaults.keys;
}

void resetControllerDefaults() {
    Settings defaults;
    std::istringstream file(kDefaultFile);
    parse(defaults, file);
    instance().pad = defaults.pad;
}

// "1", "1.5", "2": the scale without trailing zeros.
bool parseAspectRatio(const std::string& text, float& aspect) {
    if (text == "auto") {
        aspect = 0.0f;
        return true;
    }
    float value = 0.0f;
    try {
        const size_t colon = text.find(':');
        if (colon != std::string::npos) {
            const float height = std::stof(text.substr(colon + 1));
            if (height <= 0.0f) return false;
            value = std::stof(text.substr(0, colon)) / height;
        } else {
            value = std::stof(text);
        }
    } catch (...) {
        return false;
    }
    if (!(value > 0.0f)) return false;
    aspect = std::clamp(value, 16.0f / 9.0f, kMaxAspectRatio);
    return true;
}

static const char* upscaleFilterText(UpscaleFilter filter) {
    return filter == UpscaleFilter::Fsr ? "fsr" : filter == UpscaleFilter::Bilinear ? "bilinear" : "bicubic";
}

std::string aspectRatioText(float aspect) {
    if (aspect <= 0.0f) return "auto";
    static const struct { int width, height; } named[] = {{16, 9}, {21, 9}, {32, 9}, {48, 9}};
    for (const auto& n : named)
        if (std::fabs(aspect - float(n.width) / float(n.height)) < 0.002f)
            return std::to_string(n.width) + ":" + std::to_string(n.height);
    char text[32];
    snprintf(text, sizeof(text), "%.4g", aspect);
    return text;
}

std::string scaleText(float scale) {
    char text[16];
    snprintf(text, sizeof(text), "%g", scale);
    return text;
}

void saveSettings() {
    static const char* const kButtonPrompts[] = {"auto", "xbox", "playstation", "nintendo"};
    const Settings& s = instance();
    char exposureText[16], hazeColorText[16];
    snprintf(exposureText, sizeof(exposureText), "%.2f", s.exposure);
    snprintf(hazeColorText, sizeof(hazeColorText), "#%06X", unsigned(s.hazeColor & 0xFFFFFF));
    std::vector<std::tuple<std::string, std::string, std::string>> values = {
        {"game", "disc", s.disc},
        {"game", "language", languageOption(s.language).code},
        {"game", "update_check", text(s.updateCheck)},
        {"game", "settings_revision", std::to_string(s.revision)},
        {"display", "fullscreen", text(s.fullscreen)},
        {"display", "vsync", text(s.vsync)},
        {"display", "aspect_ratio", aspectRatioText(s.aspectRatio)},
        {"display", "resolution_scale", scaleText(s.resolutionScale)},
        {"display", "anisotropic_filtering", std::to_string(s.anisotropy)},
        {"display", "frame_rate_limit", std::to_string(rateOverridden ? chosenRate : s.frameRateLimit)},
        {"display", "show_fps", text(s.showFps)},
        {"display", "hdr", text(s.hdr)},
        {"display", "hdr_peak_nits", std::to_string(s.hdrPeakNits)},
        {"display", "hdr_paper_white_nits", std::to_string(s.hdrPaperWhiteNits)},
        {"display", "hdr_highlights", std::to_string(s.hdrHighlights)},
        {"display", "upscale_filter", upscaleFilterText(s.upscaleFilter)},
        {"display", "console_gamma", text(s.consoleGamma)},
        {"display", "console_gamma_revision", std::to_string(s.consoleGammaRevision)},
        {"graphics", "ambient_occlusion", text(s.ambientOcclusion)},
        {"graphics", "ao_strength", std::to_string(s.aoStrength)},
        {"graphics", "ao_radius", std::to_string(s.aoRadius)},
        {"graphics", "indirect_light", text(s.indirectLight)},
        {"graphics", "post_antialiasing", s.smaa ? "smaa" : "off"},
        {"graphics", "sharpening", std::to_string(s.sharpening)},
        {"graphics", "stable_bloom", text(s.stableBloom)},
        {"graphics", "character_shadows", text(s.characterShadows)},
        {"weather", "sky", s.sky == 1 ? "starry" : s.sky == 2 ? "full_moon" : s.sky == 3 ? "stormy" : "original"},
        {"weather", "weather", s.weather == 1 ? "rain" : s.weather == 2 ? "snow" : s.weather == 3 ? "storm" : "none"},
        {"weather", "amount", std::to_string(s.weatherAmount)},
        {"weather", "lightning", std::to_string(s.lightning)},
        {"weather", "sound", std::to_string(s.weatherSound)},
        {"graphics", "shadow_quality", s.shadowQuality == 2 ? "very_high" : s.shadowQuality == 1 ? "high" : "original"},
        {"graphics", "shadow_quality_revision", std::to_string(s.shadowQualityRevision)},
        {"graphics", "shadow_darkness", std::to_string(s.shadowDarkness)},
        {"graphics", "depth_of_field", text(s.depthOfField)},
        {"graphics", "depth_of_field_strength", std::to_string(s.depthOfFieldStrength)},
        {"graphics", "bloom_strength", std::to_string(s.bloomStrength)},
        {"graphics", "motion_blur", std::to_string(s.motionBlur)},
        {"graphics", "smooth_cutouts", text(s.smoothCutouts)},
        {"graphics", "character_detail", std::to_string(s.characterDetail)},
        {"graphics", "smooth_outlines", text(s.smoothOutlines)},
        {"graphics", "real_time_light", s.realTimeLight == 2 ? "high" : s.realTimeLight ? "low" : "off"},
        {"graphics", "real_time_light_strength", std::to_string(s.realTimeLightStrength)},
        {"graphics", "wet_floors", std::to_string(s.wetFloors)},
        {"graphics", "remastered_surfaces", std::to_string(s.remasteredSurfaces)},
        {"graphics", "smooth_caustics", text(s.smoothCaustics)},
        {"graphics", "msaa", std::to_string(s.msaa)},
        {"color", "exposure", exposureText},
        {"color", "temperature", std::to_string(s.temperature)},
        {"color", "tint", std::to_string(s.tint)},
        {"color", "contrast", std::to_string(s.contrast)},
        {"color", "saturation", std::to_string(s.saturation)},
        {"color", "vibrance", std::to_string(s.vibrance)},
        {"color", "highlight_rolloff", std::to_string(s.highlightRolloff)},
        {"color", "haze", std::to_string(s.haze)},
        {"color", "haze_distance", std::to_string(s.hazeDistance)},
        {"color", "haze_color", hazeColorText},
        {"color", "haze_height_falloff", std::to_string(s.hazeHeightFalloff)},
        {"color", "light_sources", std::to_string(s.lightSources)},
        {"audio", "volume", std::to_string(s.volume)},
        {"audio", "mute", text(s.mute)},
        {"audio", "speakers", s.speakers == 1 ? "stereo" : s.speakers == 2 ? "5.1" : "auto"},
        {"multiplayer", "enabled", text(s.multiplayer)},
        {"multiplayer", "network", s.multiplayerSteam ? "steam" : "lan"},
        {"multiplayer", "address", s.multiplayerAddress},
        {"multiplayer", "name", s.onlineName},
        {"multiplayer", "steam_findable", text(s.steamFindable)},
        {"mods", "texture_packs", text(s.texturePacks)},
        {"mods", "dump_textures", text(s.dumpTextures)},
        {"mods", "file_mods", text(s.fileMods)},
        {"extras", "enemies_stay_knocked_out", text(s.enemiesStayKnockedOut)},
        {"extras", "ceiling_no_time_limit", text(s.ceilingNoTimeLimit)},
        {"extras", "enhanced_blood", text(s.enhancedBlood)},
        {"extras", "blood_splatter", text(s.bloodSplatter)},
        {"extras", "bloody_footprints", text(s.bloodyFootprints)},
        {"extras", "bloody_sword", text(s.bloodySword)},
        {"extras", "combat_shake", std::to_string(s.combatShake)},
        {"extras", "impact_focus", std::to_string(s.impactFocus)},
        {"extras", "play_as", s.playAs},
        {"input", "mouse_sensitivity", std::to_string(s.mouseSensitivity)},
        {"input", "invert_mouse_y", text(s.invertMouseY)},
        {"input", "rumble", std::to_string(s.rumble)},
        {"input", "button_prompts", kButtonPrompts[std::clamp(s.buttonPrompts, 0, 3)]},
        {"input", "left_stick_deadzone", std::to_string(s.leftStickDeadzone)},
        {"input", "left_stick_sensitivity", std::to_string(s.leftStickSensitivity)},
        {"input", "right_stick_deadzone", std::to_string(s.rightStickDeadzone)},
        {"input", "right_stick_sensitivity", std::to_string(s.rightStickSensitivity)},
        {"input", "touch_controls", s.touchControls == 1 ? "on" : s.touchControls == 2 ? "off" : "auto"},
        {"input", "touch_opacity", std::to_string(s.touchOpacity)},
    };
    for (const auto& [key, value] : s.cheats) values.emplace_back("cheats", key, text(value));
    for (const auto& [key, value] : s.keys) values.emplace_back("keyboard", key, value);
    for (const auto& [key, value] : s.pad) values.emplace_back("controller", key, value);

    std::vector<std::string> lines;
    if (std::ifstream file{settingsPath()}) {
        for (std::string line; std::getline(file, line);) lines.push_back(line);
    }
    std::vector<bool> written(values.size());
    std::string section;
    std::map<std::string, size_t> sectionEnd;  // line after a section's last setting
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string line = content(lines[i]);
        if (line.size() > 1 && line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            sectionEnd[section] = i + 1;
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        sectionEnd[section] = i + 1;
        std::string key = trim(line.substr(0, equals));
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        for (size_t v = 0; v < values.size(); ++v)
            if (!written[v] && std::get<0>(values[v]) == section && std::get<1>(values[v]) == key) {
                lines[i] = key + " = " + std::get<2>(values[v]);
                written[v] = true;
            }
    }
    // Settings the file did not have yet go at the end of their section.
    for (size_t v = values.size(); v-- > 0;) {
        if (written[v]) continue;
        const auto& [sectionName, key, value] = values[v];
        auto it = sectionEnd.find(sectionName);
        if (it == sectionEnd.end()) {
            lines.push_back("");
            lines.push_back("[" + sectionName + "]");
            it = sectionEnd.emplace(sectionName, lines.size()).first;
        }
        lines.insert(lines.begin() + std::ptrdiff_t(it->second), key + " = " + value);
        for (auto& [name, end] : sectionEnd)
            if (end >= it->second && name != sectionName) ++end;
        ++it->second;
    }
    std::ofstream out(settingsPath(), std::ios::binary);
    for (const auto& line : lines) out << line << '\n';
}

}  // namespace tz::host
