// Rows of Options > Recomp Settings over the shared Settings object (recomp_options.h). The
// choices mirror the F1/Esc menu's (host/overlay.cpp); values set by hand in TenchuZ.ini
// show as the nearest choice until changed.
#include "host/recomp_options.h"

#include "host/color_presets.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "gpu/d3d11/texture_replace.h"
#include "host/language.h"
#include "host/launcher_link.h"
#include "host/touch_pad.h"
#include "host/update_check.h"
#include "kernel/cheats.h"
#include "kernel/mod_manager.h"
#include "kernel/play_as.h"

namespace tz::audio {
void setOutputVolume(float volume);
void applySpeakers();
}
namespace tz::host::overlay {
bool unlockAllMissions();  // F1 > Missions' button (overlay.cpp): false without a save
void requestFullscreen(bool on);  // F1 > Display's Fullscreen switch
}

namespace tz::host::recomp_options {
namespace {

using Kind = Item::Kind;

const char* const kRestartLine = "Applied the next time the game starts.";

std::string withRestart(const std::string& help) { return help + "\n" + kRestartLine; }

// On/Off row over a bool member (choice 0 = On, like the game's own rows).
Item toggle(std::string label, std::string help, bool Settings::*member, bool restart = false) {
    Item item;
    item.label = std::move(label);
    item.help = restart ? withRestart(help) : std::move(help);
    item.kind = Kind::Toggle;
    item.restart = restart;
    item.choices = {"On", "Off"};
    item.current = [member](const Settings& st) { return st.*member ? 0 : 1; };
    item.set = [member](Settings& st, int index) { st.*member = index == 0; };
    return item;
}

// A list over numeric values: the nearest one is current.
template <typename T>
Item list(std::string label, std::string help, T Settings::*member, std::vector<T> values,
          std::function<std::string(T)> text, bool restart = false) {
    Item item;
    item.label = std::move(label);
    item.help = restart ? withRestart(help) : std::move(help);
    item.kind = Kind::List;
    item.restart = restart;
    for (T value : values) item.choices.push_back(text(value));
    item.current = [member, values](const Settings& st) {
        int best = 0;
        double distance = 1e30;
        for (size_t i = 0; i < values.size(); ++i) {
            const double d = std::fabs(double(values[i]) - double(st.*member));
            if (d < distance) distance = d, best = int(i);
        }
        return best;
    };
    item.set = [member, values](Settings& st, int index) { st.*member = values[size_t(index)]; };
    return item;
}

std::vector<int> range(int from, int to, int step) {
    std::vector<int> values;
    for (int v = from; v <= to; v += step) values.push_back(v);
    return values;
}

// At most two help lines of about `width` characters: the first sentences that fit.
std::string shortHelp(const std::string& text, size_t width = 50) {
    std::vector<std::string> words;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find(' ', start);
        if (end == std::string::npos) end = text.size();
        if (end > start) words.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    std::string lines[2];
    int line = 0;
    std::string sentence[2];  // the lines as of the last sentence end that fit
    for (const std::string& word : words) {
        if (!lines[line].empty() && lines[line].size() + 1 + word.size() > width) {
            if (line == 1) break;
            line = 1;
        }
        if (!lines[line].empty()) lines[line] += ' ';
        lines[line] += word;
        if (word.back() == '.' || word.back() == '!') sentence[0] = lines[0], sentence[1] = line ? lines[1] : "";
    }
    if (sentence[0].empty()) sentence[0] = lines[0], sentence[1] = lines[1];
    return sentence[1].empty() ? sentence[0] : sentence[0] + "\n" + sentence[1];
}

std::string percent(int value) { return std::to_string(value) + "%"; }
std::string percentOrOff(int value) { return value ? percent(value) : "Off"; }

void applyVolume() {
    const Settings& st = settings();
    audio::setOutputVolume(st.mute ? 0.0f : st.volume / 100.0f);
}

std::vector<Category> build() {
    std::vector<Category> out;

    Category display{"Display", "Frame rate, resolution and picture shape.", {}};
    {
        Item rate = list<int>("Frame Rate Limit",
                              "30 is the original pacing. Game speed stays the same.\n"
                              "Switching to or from 30 applies on the next start.",
                              &Settings::frameRateLimit, {30, 60, 120, 144, 165, 240, 0},
                              [](int v) { return v ? std::to_string(v) : std::string("Unlimited"); });
        // Multiplayer holds everyone at 30 fps (settings.cpp keeps the player's own choice).
        rate.enabled = [] { return chosenFrameRateLimit() == settings().frameRateLimit; };
        rate.disabledText = "30 (multiplayer)";
        display.items.push_back(rate);
    }
    {
        Item fullscreen = toggle("Fullscreen", "Borderless fullscreen (Alt+Enter or F11).", &Settings::fullscreen);
        fullscreen.applied = [] { overlay::requestFullscreen(settings().fullscreen); };
        display.items.push_back(fullscreen);
    }
    display.items.push_back(toggle("VSync", "Wait for the display's refresh (no tearing).", &Settings::vsync));
    display.items.push_back(toggle("Show FPS Counter", "Frame rate counter in the top left corner.", &Settings::showFps));
    {
        Item filter;
        filter.label = "Upscaling Filter";
        filter.help = "Enlarges the picture to a bigger window.\nFSR 1: for low internal resolutions.";
        filter.choices = {"Bicubic", "Bilinear", "FSR 1"};
        filter.current = [](const Settings& st) { return int(st.upscaleFilter); };
        filter.set = [](Settings& st, int index) { st.upscaleFilter = UpscaleFilter(index); };
        display.items.push_back(filter);
    }
    display.items.push_back(toggle("Console Gamma", "The brightness curve the game sets for the\nconsole's video output. Black turns grey.",
                                   &Settings::consoleGamma));
    display.items.push_back(toggle("HDR", "HDR10 output. Needs \"Use HDR\" turned on\nin the Windows display settings.", &Settings::hdr));
    {
        auto nits = [](int v) { return v ? std::to_string(v) + " nits" : std::string("Auto"); };
        Item peak = list<int>("HDR Peak Brightness", "The brightest the display shows.\nAuto: what the display reports.",
                              &Settings::hdrPeakNits, {0, 400, 600, 800, 1000, 1500, 2000, 3000, 4000}, nits);
        peak.enabled = [] { return settings().hdr; };
        display.items.push_back(peak);
        Item paper = list<int>("HDR Paper White", "Brightness of the HUD, menus and movies.\nAuto: Windows' SDR brightness.",
                               &Settings::hdrPaperWhiteNits, {0, 80, 100, 150, 200, 250, 300, 400}, nits);
        paper.enabled = [] { return settings().hdr; };
        display.items.push_back(paper);
        Item highlights = list<int>("HDR Highlights", "How bright highlights of the 3D scene get.",
                                    &Settings::hdrHighlights, range(0, 200, 10), percent);
        highlights.enabled = [] { return settings().hdr; };
        display.items.push_back(highlights);
    }
    display.items.push_back(list<float>("Internal Resolution", "Rendering resolution. Higher needs much\nmore video memory.",
                                        &Settings::resolutionScale, {0.5f, 0.75f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f},
                                        [](float v) {
                                            static const std::pair<float, const char*> names[] = {
                                                {0.5f, "360p"}, {0.75f, "540p"}, {1.0f, "720p"}, {1.5f, "1080p"},
                                                {2.0f, "1440p"}, {3.0f, "4K"}, {4.0f, "5K"}};
                                            for (const auto& [value, name] : names)
                                                if (value == v) return std::string(name);
                                            return std::string("720p");
                                        },
                                        true));
    {
        Item aspect;
        aspect.label = "Aspect Ratio";
        aspect.help = withRestart("Wider shapes show more at the sides.");
        aspect.restart = true;
        static const float values[] = {16.0f / 9.0f, 21.0f / 9.0f, 32.0f / 9.0f, 0.0f};
        aspect.choices = {"16:9", "21:9", "32:9", "Fit Screen"};
        aspect.current = [](const Settings& st) {
            for (int i = 0; i < 4; ++i)
                if (aspectRatioText(values[i]) == aspectRatioText(st.aspectRatio)) return i;
            return 0;
        };
        aspect.set = [](Settings& st, int index) { st.aspectRatio = values[index]; };
        display.items.push_back(aspect);
    }
    display.items.push_back(list<int>("Anisotropic Filtering", "Sharper textures at a slant.", &Settings::anisotropy,
                                      {1, 2, 4, 8, 16},
                                      [](int v) { return v <= 1 ? std::string("Off") : std::to_string(v) + "x"; }, true));
    out.push_back(display);

    Category graphics{"Graphics", "The game's effects, and new ones.", {}};
    graphics.items.push_back(toggle("Ambient Occlusion", "Soft shadows in corners, under eaves\nand around objects on the ground.",
                                    &Settings::ambientOcclusion));
    graphics.items.push_back(list<int>("Occlusion Strength", "How dark the ambient occlusion is.", &Settings::aoStrength,
                                       range(0, 200, 10), percent));
    graphics.items.push_back(list<int>("Occlusion Radius", "How far the ambient occlusion reaches,\nin game units.",
                                       &Settings::aoRadius, range(10, 400, 10), [](int v) { return std::to_string(v); }));
    graphics.items.push_back(toggle("Indirect Light", "Experimental, with ambient occlusion:\nlight bounced off nearby surfaces.",
                                    &Settings::indirectLight));
    {
        Item smoothing;
        smoothing.label = "Post Anti-Aliasing";
        smoothing.help = "SMAA smooths the edges left in the 3D scene.\nMay soften fine textures a little.";
        smoothing.choices = {"Off", "SMAA"};
        smoothing.current = [](const Settings& st) { return st.smaa ? 1 : 0; };
        smoothing.set = [](Settings& st, int index) { st.smaa = index == 1; };
        graphics.items.push_back(smoothing);
    }
    graphics.items.push_back(list<int>("Sharpening", "Contrast-adaptive sharpening of the 3D scene.", &Settings::sharpening,
                                       range(0, 100, 10), percentOrOff));
    graphics.items.push_back(toggle("Stable Bloom", "Above 720p: bloom from the original\nfootprint, no sparkle.", &Settings::stableBloom));
    graphics.items.push_back(list<int>("Bloom Strength", "Glow around bright light.\n100%: the original.", &Settings::bloomStrength,
                                       range(0, 150, 10), percentOrOff));
    graphics.items.push_back(list<int>("Motion Blur", "The game's blur in kills and effects.\n100%: the original.",
                                       &Settings::motionBlur, range(0, 100, 10), percentOrOff));
    graphics.items.push_back(toggle("Character Shadows", "Shadows of characters and objects.\nOff is faster on integrated graphics.",
                                    &Settings::characterShadows));
    {
        Item quality = list<int>("Shadow Quality", "Original: as on the Xbox 360, beside the feet.",
                                 &Settings::shadowQuality, {0, 1, 2},
                                 [](int v) { return std::string(v == 2 ? "Very High" : v == 1 ? "High" : "Original"); }, true);
        quality.enabled = [] { return settings().characterShadows; };
        graphics.items.push_back(quality);
        Item darkness = list<int>("Shadow Darkness", "How dark the shadows are. 30%: the original.\nNot with the Original quality.",
                                  &Settings::shadowDarkness, range(30, 90, 10), percent);
        darkness.enabled = [] { return settings().characterShadows && settings().shadowQuality > 0; };
        graphics.items.push_back(darkness);
    }
    graphics.items.push_back(toggle("Depth of Field", "The original blurs distant scenery slightly.\nOff keeps everything sharp.",
                                    &Settings::depthOfField));
    {
        Item strength = list<int>("Depth of Field Strength", "How strong the depth of field is.\n100%: the original.",
                                  &Settings::depthOfFieldStrength, range(0, 100, 10), percent);
        strength.enabled = [] { return settings().depthOfField; };
        graphics.items.push_back(strength);
        Item cutouts = toggle("Smooth Cut-Out Edges", "Leaves, fences and cloth without jagged edges.\nNeeds Anti-Aliasing, best at 4x or 8x.",
                              &Settings::smoothCutouts);
        cutouts.enabled = [] { return settings().msaa > 1; };
        graphics.items.push_back(cutouts);
        graphics.items.push_back(toggle("Smooth Water Caustics", "Light from water moves evenly on walls.\nShows above 30 FPS.",
                                        &Settings::smoothCaustics));
    }
    {
        Item packs = toggle("Texture Packs", "Replacement textures from mods/textures.", &Settings::texturePacks);
        packs.applied = [] { gpu::texture_replace::reload(); };
        graphics.items.push_back(packs);
    }
    graphics.items.push_back(toggle("Dump Textures", "Saves each new game texture to\nmods/dump/textures, to make packs from.",
                                    &Settings::dumpTextures));
    graphics.items.push_back(list<int>("Anti-Aliasing", "Multisample anti-aliasing of the 3D scene.", &Settings::msaa,
                                       {1, 2, 4, 8},
                                       [](int v) { return v <= 1 ? std::string("Off") : std::to_string(v) + "x"; }, true));
    out.push_back(graphics);

    Category remastered{"Remastered Graphics", "New surfaces on top of the game's own.\nAll off: the original.", {}};
    remastered.items.push_back(list<int>("Remastered Surfaces", "Fine wood, plaster, stone and earth.\nOff: the original.",
                                         &Settings::remasteredSurfaces, range(0, 100, 10), percentOrOff));
    remastered.items.push_back(list<int>("Wet Floors", "Wet ground that mirrors what is above it.\nOff: the original.",
                                         &Settings::wetFloors, range(0, 100, 10), percentOrOff));
    remastered.items.push_back(list<int>("Character Detail", "Folds, weave and armor catch the light.\nOff: the original.",
                                         &Settings::characterDetail, range(0, 100, 10), percentOrOff));
    remastered.items.push_back(toggle("Smoother Outlines", "Round heads, shoulders and limbs.\nOff: the original.", &Settings::smoothOutlines));
    remastered.items.push_back(list<int>("Real-Time Light", "Lanterns and fires cast soft shadows.\nHigh: light also bounces, for strong PCs.",
                                         &Settings::realTimeLight, {0, 1, 2}, [](int v) { return std::string(v == 2 ? "High" : v ? "Low" : "Off"); }));
    {
        Item strength = list<int>("Light Strength", "How strong the real-time light is.", &Settings::realTimeLightStrength, range(10, 100, 10), percent);
        strength.enabled = [] { return settings().realTimeLight != 0; };
        remastered.items.push_back(strength);
    }
    out.push_back(remastered);

    Category weather{"Sky & Weather", "New night skies, rain, snow and storms.\nFor the picture and the sound only.", {}};
    weather.items.push_back(list<int>("Sky", "The stage keeps its own light.\nStormy has lightning.", &Settings::sky, {0, 1, 2, 3},
                                      [](int v) { return std::string(v == 1 ? "Starry" : v == 2 ? "Full Moon" : v == 3 ? "Stormy" : "Original"); }));
    weather.items.push_back(list<int>("Weather", "Guards see and hear as always.\nIt stays dry under roofs.", &Settings::weather, {0, 1, 2, 3},
                                      [](int v) { return std::string(v == 1 ? "Rain" : v == 2 ? "Snow" : v == 3 ? "Storm" : "None"); }));
    {
        Item amount = list<int>("Amount", "How much rain or snow falls.", &Settings::weatherAmount, range(10, 100, 10), percent);
        amount.enabled = [] { return settings().weather != 0; };
        weather.items.push_back(amount);
        Item lightning = list<int>("Lightning", "How bright the flashes are.\nOff if flashing light is a problem for you.",
                                   &Settings::lightning, range(0, 100, 10), percentOrOff);
        lightning.enabled = [] { return settings().weather == 3 || settings().sky == 3; };
        weather.items.push_back(lightning);
        Item sound = list<int>("Weather Sound", "How loud rain, wind and thunder are.", &Settings::weatherSound, range(0, 100, 10), percentOrOff);
        sound.enabled = [] { return settings().weather != 0 || settings().sky == 3; };
        weather.items.push_back(sound);
    }
    out.push_back(weather);

    Category color{"Color & Lighting", "Color grading of the 3D scene.\nThe HUD and menus keep their colors.", {}};
    {
        Item preset;
        preset.label = "Color Preset";
        preset.help = "A ready-made look for the settings below.";
        for (const ColorPreset& p : kColorPresets) preset.choices.push_back(p.name);
        preset.choices.push_back("Custom");  // shown when the settings match no preset; choosing it changes nothing
        preset.current = [](const Settings& st) {
            int index = 0;
            while (index < int(std::size(kColorPresets)) && !matches(st, kColorPresets[index])) ++index;
            return index;
        };
        preset.set = [](Settings& st, int index) {
            if (index < int(std::size(kColorPresets))) applyPreset(st, kColorPresets[index]);
        };
        color.items.push_back(preset);
    }
    color.items.push_back(list<float>("Exposure", "Brightness of the 3D scene, in stops.", &Settings::exposure,
                                      {-2.0f, -1.5f, -1.0f, -0.75f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f},
                                      [](float v) {
                                          char text[16];
                                          snprintf(text, sizeof(text), "%+.2f", v);
                                          return v == 0.0f ? std::string("0") : std::string(text);
                                      }));
    {
        auto signedText = [](const char* below, const char* above) {
            return std::function<std::string(int)>([below, above](int v) {
                if (v == 0) return std::string("0");
                return v > 0 ? "+" + std::to_string(v) + " " + above : std::to_string(v) + " " + below;
            });
        };
        color.items.push_back(list<int>("Temperature", "White balance: cooler or warmer light.", &Settings::temperature,
                                        range(-100, 100, 10), signedText("cool", "warm")));
        color.items.push_back(list<int>("Tint", "White balance: greener or more magenta.", &Settings::tint,
                                        range(-100, 100, 10), signedText("green", "magenta")));
    }
    color.items.push_back(list<int>("Contrast", "Contrast around mid grey.", &Settings::contrast, range(50, 150, 5), percent));
    color.items.push_back(list<int>("Saturation", "Color strength.", &Settings::saturation, range(0, 200, 10), percent));
    color.items.push_back(list<int>("Vibrance", "Saturates muted colors more than vivid ones.", &Settings::vibrance,
                                    range(0, 100, 10), percent));
    color.items.push_back(list<int>("Highlight Roll-Off", "Bright light fades softly toward white.\nNot used with HDR.",
                                    &Settings::highlightRolloff, range(0, 100, 10), percentOrOff));
    color.items.push_back(list<int>("Atmospheric Haze", "Distant scenery fades into the haze color.\nHaze color: F1/Esc > Color.",
                                    &Settings::haze, range(0, 100, 10), percentOrOff));
    {
        Item distance = list<int>("Haze Distance", "Where the haze is complete, in game units.", &Settings::hazeDistance,
                                  {1000, 2000, 3000, 4000, 6000, 8000, 10000, 15000, 20000, 30000},
                                  [](int v) { return std::to_string(v); });
        distance.enabled = [] { return settings().haze > 0; };
        color.items.push_back(distance);
        Item height = list<int>("Haze Height Falloff", "Keeps the haze near the ground.\nOff: the same at every height.",
                                &Settings::hazeHeightFalloff, range(0, 100, 10), percentOrOff);
        height.enabled = [] { return settings().haze > 0; };
        color.items.push_back(height);
    }
    color.items.push_back(list<int>("Light Sources", "Light that lanterns and lamps cast on walls\nand floors. 0%: their light off.",
                                    &Settings::lightSources, range(0, 300, 10), percent));
    out.push_back(color);

    Category audio{"Audio", "Master volume and speakers.", {}};
    {
        Item volume = list<int>("Master Volume", "Volume of everything the game plays.\nThe game's own Sound Settings still apply.",
                                &Settings::volume, range(0, 100, 5), percent);
        volume.applied = applyVolume;
        audio.items.push_back(volume);
        Item mute = toggle("Mute", "Silences the game.", &Settings::mute);
        mute.applied = applyVolume;
        audio.items.push_back(mute);
        Item speakers;
        speakers.label = "Speakers";
        speakers.help = "Auto: what your sound device is set to.\n5.1: also for virtual surround on headphones.";
        speakers.choices = {"Auto", "Stereo", "5.1"};
        speakers.current = [](const Settings& st) { return std::clamp(st.speakers, 0, 2); };
        speakers.set = [](Settings& st, int index) { st.speakers = index; };
        speakers.applied = [] { audio::applySpeakers(); };
        audio.items.push_back(speakers);
    }
    out.push_back(audio);

    Category input{"Controls", "Vibration, prompts, mouse.\nButton mapping: F1/Esc > Controls.", {}};
    input.items.push_back(list<int>("Vibration", "Controller vibration strength.", &Settings::rumble, range(0, 100, 10),
                                    percentOrOff));
    {
        // [input] button_prompts: the buttons drawn in the game's hints (gpu/d3d11/button_prompts.cpp).
        Item prompts;
        prompts.label = "Button Prompts";
        prompts.help = "Buttons shown in hints and tutorials.\nAuto: the controller you use.";
        prompts.choices = {"Auto", "Xbox", "PlayStation", "Nintendo"};
        prompts.current = [](const Settings& st) { return std::clamp(st.buttonPrompts, 0, 3); };
        prompts.set = [](Settings& st, int index) { st.buttonPrompts = index; };
        input.items.push_back(prompts);
    }
    // [input] left/right_stick_deadzone and _sensitivity (host/stick_shape.h, issue #30).
    input.items.push_back(list<int>("Left Stick Dead Zone", "Tilt that still counts as centered.\n0%: the game's own only.",
                                    &Settings::leftStickDeadzone, range(0, 50, 5), percent));
    input.items.push_back(list<int>("Left Stick Sensitivity", "Above 100%: full speed with less tilt.",
                                    &Settings::leftStickSensitivity, range(50, 200, 10), percent));
    input.items.push_back(list<int>("Right Stick Dead Zone", "Tilt that still counts as centered.\n0%: the game's own only.",
                                    &Settings::rightStickDeadzone, range(0, 50, 5), percent));
    input.items.push_back(list<int>("Right Stick Sensitivity", "How fast the stick turns the camera.\nAbove 100%: faster.",
                                    &Settings::rightStickSensitivity, range(50, 200, 10), percent));
#ifdef __ANDROID__
    {
        // [input] touch_controls / touch_opacity, shared with the Android launcher's Controls page.
        Item touch;
        touch.label = "Touch Controls";
        touch.help = "Auto: hidden while you use a controller.\nOff: turn it back on in the app's Controls page.";
        touch.choices = {"Auto", "On", "Off"};
        touch.current = [](const Settings& st) { return std::clamp(st.touchControls, 0, 2); };
        touch.set = [](Settings& st, int index) { st.touchControls = index; };
        touch.applied = applyTouchSettings;
        input.items.push_back(touch);
        Item opacity = list<int>("Touch Controls Opacity", "How visible the on-screen pad is.", &Settings::touchOpacity,
                                 range(20, 100, 5), percent);
        opacity.applied = applyTouchSettings;
        opacity.enabled = [] { return settings().touchControls != 2; };
        input.items.push_back(opacity);
    }
#endif
    {
        std::vector<float> speeds;
        for (int i = 2; i <= 30; ++i) speeds.push_back(i / 10.0f);
        input.items.push_back(list<float>("Mouse Sensitivity", "How fast the mouse turns the camera.",
                                          &Settings::mouseSensitivity, speeds, [](float v) {
                                              char text[16];
                                              snprintf(text, sizeof(text), "%.1f", v);
                                              return std::string(text);
                                          }));
    }
    input.items.push_back(toggle("Invert Mouse Y", "Mouse up looks down.", &Settings::invertMouseY));
    out.push_back(input);

    Category multiplayer{"Multiplayer", "System Link over LAN, VPN or Steam.\nAddress, name, friends: F1/Esc > Multiplayer.", {}};
    multiplayer.items.push_back(toggle("Play with Other PCs", "System Link. The game runs at 30 fps.", &Settings::multiplayer, true));
    {
        Item network;
        network.label = "Network";
        network.help = withRestart("LAN or VPN, or players through Steam.");
        network.restart = true;
        network.choices = {"LAN or VPN", "Steam"};
        network.current = [](const Settings& st) { return st.multiplayerSteam ? 1 : 0; };
        network.set = [](Settings& st, int index) { st.multiplayerSteam = index == 1; };
        network.enabled = [] { return settings().multiplayer; };
        multiplayer.items.push_back(network);
        Item findable = toggle("Findable on Steam", "Players who know your friend code find you.", &Settings::steamFindable, true);
        findable.enabled = [] { return settings().multiplayer && settings().multiplayerSteam; };
        multiplayer.items.push_back(findable);
    }
    out.push_back(multiplayer);

    Category missions{"Missions", "Mission Select offers the missions\nyour save has cleared.", {}};
    {
        Item unlock;
        unlock.label = "Unlock All Missions";
        unlock.help = "Marks all 50 missions cleared in your save.\nThe original is kept as tenchu.bin.bak.";
        unlock.kind = Kind::Action;
        unlock.confirm = true;
        unlock.resettable = false;
        static bool unlocked = false;
        unlock.action = [] { unlocked = overlay::unlockAllMissions(); };
        unlock.results = {"Done. Load the save again (title > Continue)\nto choose any mission.",
                          "No save found. Save the game once,\nthen try again."};
        unlock.result = [results = unlock.results] { return unlocked ? results[0] : results[1]; };
        missions.items.push_back(unlock);
    }
    out.push_back(missions);

    Category cheatList{"Cheats", "Trainer cheats. They stay on until you\nturn them off.", {}};
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < cheats::count(); ++i) {
            const cheats::Info& cheat = cheats::info(i);
            if (cheat.action != (pass == 1)) continue;
            Item item;
            item.label = cheat.name;
            item.help = shortHelp(cheat.help);
            item.resettable = false;
            if (cheat.action) {
                item.kind = Kind::Action;
                item.action = [i] { cheats::choose(i, true); };
                item.results = {"Done."};
                item.result = [] { return std::string("Done."); };
            } else {
                item.kind = Kind::Toggle;
                item.choices = {"On", "Off"};
                item.current = [i](const Settings&) { return cheats::enabled(i) ? 0 : 1; };
                item.set = [i](Settings&, int index) { cheats::choose(i, index == 0); };
            }
            cheatList.items.push_back(item);
        }
    out.push_back(cheatList);

    Category modList{"Mods", "Mods replace game files.\nAdd mods: F1/Esc > Mods.", {}};
    modList.items.push_back(toggle("Use Mods", "Mods load when the game starts.", &Settings::fileMods, true));
    for (const mods::Mod& mod : mods::list()) {
        if (!mod.error.empty()) continue;
        Item item;
        item.label = mod.name;
        item.help = withRestart(mod.source == "zip" ? "A mod zip from mods/files." : "A mod folder in mods/files.");
        item.kind = Kind::Toggle;
        item.restart = true;
        item.resettable = false;
        item.choices = {"On", "Off"};
        const std::string name = mod.name;
        item.current = [name](const Settings&) {
            for (const mods::Mod& m : mods::list())
                if (m.name == name) return m.enabled ? 0 : 1;
            return 1;
        };
        item.set = [name](Settings&, int index) { mods::setEnabled(name, index == 0); };
        item.enabled = [] { return settings().fileMods; };
        modList.items.push_back(item);
    }
    out.push_back(modList);

    Category extras{"Extras", "Changes the game was not made for.", {}};
    extras.items.push_back(toggle("Knocked-Out Enemies Stay Down",
                                  "Only another enemy wakes them.\nOff: they also wake after three minutes.",
                                  &Settings::enemiesStayKnockedOut));
    extras.items.push_back(toggle("No Ceiling Time Limit",
                                  "Hang from ceilings as long as you like.\nOff: 10, 30 or 90 seconds, by skill.",
                                  &Settings::ceilingNoTimeLimit));
    extras.items.push_back(toggle("Enhanced Blood", "More and redder blood. Pools of blood\nstay as long as the bodies.",
                                  &Settings::enhancedBlood));
    extras.items.push_back(toggle("Blood Splatter", "Hits and kills leave splatters of blood\non walls and on the ground.",
                                  &Settings::bloodSplatter));
    extras.items.push_back(toggle("Bloody Footprints", "Walk through blood and leave footprints\nfor a short while.",
                                  &Settings::bloodyFootprints));
    extras.items.push_back(toggle("Bloody Sword", "A killing blow leaves blood on the blade, and the\nlast swing throws it off. Off: the original.",
                                  &Settings::bloodySword));
    extras.items.push_back(list<int>("Combat Camera Shake", "The camera shakes when a fight lands a hit.\nOff: the original.",
                                     &Settings::combatShake, range(0, 100, 10), percentOrOff));
    extras.items.push_back(list<int>("Impact Focus", "The picture pulls in when a fight lands a hit.\nOff: the original.",
                                     &Settings::impactFocus, range(0, 100, 10), percentOrOff));
    {
        Item playAs;
        playAs.label = "Play As";
        playAs.help = "A game character as your ninja. Once a\nsave is loaded, it needs a restart.";
        playAs.choices = {"Your Ninja"};
        std::vector<std::string> ids = {""};
        for (const auto& c : playas::characters()) {
            playAs.choices.push_back(c.label);
            ids.push_back(c.id);
        }
        playAs.current = [ids](const Settings& st) {
            for (size_t i = 0; i < ids.size(); ++i)
                if (ids[i] == st.playAs) return int(i);
            return 0;
        };
        playAs.set = [ids](Settings& st, int index) { st.playAs = ids[size_t(index)]; };
        playAs.applied = [] { playas::prepare(); };
        extras.items.push_back(playAs);
    }
    out.push_back(extras);

    Category game{"Game", std::string("Language, updates and launcher.\nVersion ") + update::version() + ".", {}};
    {
        Item language;
        language.label = "Language";
        language.help = withRestart("Language of the game's text.");
        language.restart = true;
        for (const auto& option : kLanguages) language.choices.push_back(option.name);
        language.current = [](const Settings& st) {
            for (size_t i = 0; i < std::size(kLanguages); ++i)
                if (kLanguages[i].value == st.language) return int(i);
            return 0;
        };
        language.set = [](Settings& st, int index) { st.language = kLanguages[index].value; };
        game.items.push_back(language);
    }
    game.items.push_back(toggle("Check for Updates", "Look for a newer release when the game starts.", &Settings::updateCheck));
    {
        Item original;
        original.label = "Original Look and Rules";
        original.help = "The picture and rules of the Xbox 360 game.\nResolution, controls, mods and cheats stay.";
        original.kind = Kind::Action;
        original.confirm = true;
        original.resettable = false;
        original.action = restoreOriginal;
        original.results = {"The original look and rules are set."};
        original.result = [] { return std::string("The original look and rules are set."); };
        game.items.push_back(original);
    }
    if (launcher_link::available()) {
        Item launcher;
        launcher.label = "Open Launcher";
        launcher.help = "Closes the game and opens the launcher.\nProgress since your last save is lost.";
        launcher.kind = Kind::Action;
        launcher.confirm = true;
        launcher.resettable = false;
        launcher.action = [] {
            saveSettings();
            if (launcher_link::open()) ExitProcess(0);
        };
        launcher.results = {"The launcher could not be opened."};
        launcher.result = [] { return std::string("The launcher could not be opened."); };
        game.items.push_back(launcher);
    }
    out.push_back(game);
    return out;
}

}  // namespace

// The settings as the game started with them (restart rows compare against these).
const Settings& startSettings() {
    static const Settings start = settings();
    return start;
}

const std::vector<Category>& categories() {
    startSettings();
    static const std::vector<Category> all = build();
    return all;
}

bool restartPending() {
    const Settings& now = settings();
    const Settings& start = startSettings();
    if (mods::restartNeeded()) return true;
    if (playas::restartNeeded()) return true;  // the game loads the player model once (issue #26)
    // Switching to or from 30 changes the presentation interval, fixed at start (settings.cpp).
    if ((now.frameRateLimit == 30) != (start.frameRateLimit == 30) && chosenFrameRateLimit() == now.frameRateLimit)
        return true;
    for (const Category& category : categories())
        for (const Item& item : category.items)
            if (item.restart && item.kind != Kind::Action && item.resettable && item.current(now) != item.current(start))
                return true;
    return false;
}

bool restartNow() {
    saveSettings();
    if (!update::restart()) return false;
    ExitProcess(0);
}

const char* restartLabel() { return "Restart Now"; }
const char* restartHelp() { return "Restart the game to apply your changes.\nProgress since your last save is lost."; }
const char* restartConfirmHelp() { return "Press A again to restart the game now.\nAny other button cancels."; }
const char* confirmHelp() { return "Press A again to confirm.\nAny other button cancels."; }

const char* entryLabel() { return "Recomp Settings"; }
const char* entryHelp() { return "Display, graphics, audio and other\nsettings of the PC version."; }

bool choose(const Item& item, int index) {
    if (item.kind == Kind::Action || item.choices.empty()) return false;
    if (item.enabled && !item.enabled()) return false;
    index = std::clamp(index, 0, int(item.choices.size()) - 1);
    Settings& st = editableSettings();
    if (item.current(st) == index) return false;
    item.set(st, index);
    if (item.applied) item.applied();
    saveSettings();
    return true;
}

void resetToDefaults() {
    const Settings defaults = defaultSettings();
    Settings& st = editableSettings();
    for (const Category& category : categories())
        for (const Item& item : category.items) {
            if (item.kind == Kind::Action || !item.resettable || (item.enabled && !item.enabled())) continue;
            item.set(st, item.current(defaults));
            if (item.applied) item.applied();
        }
    saveSettings();
}

void restoreOriginal() {
    setOriginalLookAndRules(editableSettings());
    playas::prepare();
    saveSettings();
}

std::vector<std::string> rowTexts() {
    std::set<std::string> texts;
    for (const Category& category : categories()) {
        texts.insert(category.label);
        for (const Item& item : category.items) {
            texts.insert(item.label);
            if (item.kind == Kind::List) texts.insert(item.choices.begin(), item.choices.end());
        }
    }
    texts.insert("Reset to Defaults");
    texts.insert(restartLabel());
    for (const Category& category : categories())
        for (const Item& item : category.items)
            if (!item.disabledText.empty()) texts.insert(item.disabledText);
    return {texts.begin(), texts.end()};
}

std::vector<std::string> helpLines() {
    std::set<std::string> lines;
    auto add = [&](const std::string& help) {
        size_t start = 0;
        while (start <= help.size()) {
            const size_t end = help.find('\n', start);
            lines.insert(help.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos) break;
            start = end + 1;
        }
    };
    add(entryHelp());
    add("Every Recomp Setting back to its default.");
    add("Press A to restore every Recomp Setting.");
    add("Press A again to restore every Recomp Setting.");
    add("Any other button cancels.");
    add(restartHelp());
    add(restartConfirmHelp());
    add(confirmHelp());
    for (const Category& category : categories()) {
        add(category.help);
        for (const Item& item : category.items) {
            add(item.help);
            for (const std::string& result : item.results) add(result);
        }
    }
    return {lines.begin(), lines.end()};
}

}  // namespace tz::host::recomp_options
