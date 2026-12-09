// Rows of Options > Recomp Settings over the shared Settings object (recomp_options.h). The
// choices mirror the F1/Esc menu's (host/overlay.cpp); values set by hand in TenchuZ.ini
// show as the nearest choice until changed.
#include "host/recomp_options.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "gpu/d3d11/texture_replace.h"
#include "host/language.h"

namespace tz::audio {
void setOutputVolume(float volume);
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
        display.items.push_back(rate);
    }
    display.items.push_back(toggle("VSync", "Wait for the display's refresh (no tearing).", &Settings::vsync));
    display.items.push_back(toggle("Show FPS Counter", "Frame rate counter in the top left corner.", &Settings::showFps));
    {
        Item filter;
        filter.label = "Upscaling Filter";
        filter.help = "How the picture is enlarged to a bigger window.";
        filter.choices = {"Bicubic", "Bilinear"};
        filter.current = [](const Settings& st) { return st.upscaleBicubic ? 0 : 1; };
        filter.set = [](Settings& st, int index) { st.upscaleBicubic = index == 0; };
        display.items.push_back(filter);
    }
    display.items.push_back(toggle("HDR", "HDR10 output. Needs \"Use HDR\" turned on\nin the Windows display settings.", &Settings::hdr));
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

    Category graphics{"Graphics", "Effects the original does not have.", {}};
    graphics.items.push_back(toggle("Ambient Occlusion", "Soft shadows in corners, under eaves\nand around objects on the ground.",
                                    &Settings::ambientOcclusion));
    graphics.items.push_back(list<int>("Occlusion Strength", "How dark the ambient occlusion is.", &Settings::aoStrength,
                                       range(0, 200, 10), percent));
    graphics.items.push_back(list<int>("Occlusion Radius", "How far the ambient occlusion reaches,\nin game units.",
                                       &Settings::aoRadius, range(10, 400, 10), [](int v) { return std::to_string(v); }));
    graphics.items.push_back(toggle("Indirect Light", "Experimental, with ambient occlusion:\nlight bounced off nearby surfaces.",
                                    &Settings::indirectLight));
    graphics.items.push_back(list<int>("Sharpening", "Contrast-adaptive sharpening of the 3D scene.", &Settings::sharpening,
                                       range(0, 100, 10), percentOrOff));
    graphics.items.push_back(toggle("Stable Bloom", "Above 720p: bloom from the original\nfootprint, no sparkle.", &Settings::stableBloom));
    graphics.items.push_back(toggle("Character Shadows", "Shadows of characters and objects.\nOff is faster on integrated graphics.",
                                    &Settings::characterShadows));
    graphics.items.push_back(toggle("Depth of Field", "The original blurs distant scenery slightly.\nOff keeps everything sharp.",
                                    &Settings::depthOfField));
    {
        Item packs = toggle("Texture Packs", "Replacement textures from mods/textures.", &Settings::texturePacks);
        packs.applied = [] { gpu::texture_replace::reload(); };
        graphics.items.push_back(packs);
    }
    graphics.items.push_back(list<int>("Anti-Aliasing", "Multisample anti-aliasing of the 3D scene.", &Settings::msaa,
                                       {1, 2, 4, 8},
                                       [](int v) { return v <= 1 ? std::string("Off") : std::to_string(v) + "x"; }, true));
    out.push_back(graphics);

    Category color{"Color & Lighting", "Color grading of the 3D scene.\nThe HUD and menus keep their colors.", {}};
    color.items.push_back(list<float>("Exposure", "Brightness of the 3D scene, in stops.", &Settings::exposure,
                                      {-2.0f, -1.5f, -1.0f, -0.75f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.5f, 2.0f},
                                      [](float v) {
                                          char text[16];
                                          snprintf(text, sizeof(text), "%+.2f", v);
                                          return v == 0.0f ? std::string("0") : std::string(text);
                                      }));
    color.items.push_back(list<int>("Contrast", "Contrast around mid grey.", &Settings::contrast, range(50, 150, 5), percent));
    color.items.push_back(list<int>("Saturation", "Color strength.", &Settings::saturation, range(0, 200, 10), percent));
    color.items.push_back(list<int>("Vibrance", "Saturates muted colors more than vivid ones.", &Settings::vibrance,
                                    range(0, 100, 10), percent));
    color.items.push_back(list<int>("Atmospheric Haze", "Distant scenery fades into the haze color.", &Settings::haze,
                                    range(0, 100, 10), percentOrOff));
    out.push_back(color);

    Category audio{"Audio", "Master volume of the recomp.", {}};
    {
        Item volume = list<int>("Master Volume", "Volume of everything the game plays.\nThe game's own Sound Settings still apply.",
                                &Settings::volume, range(0, 100, 5), percent);
        volume.applied = applyVolume;
        audio.items.push_back(volume);
        Item mute = toggle("Mute", "Silences the game.", &Settings::mute);
        mute.applied = applyVolume;
        audio.items.push_back(mute);
    }
    out.push_back(audio);

    Category input{"Input", "Vibration, mouse and keyboard.", {}};
    input.items.push_back(list<int>("Vibration", "Controller vibration strength.", &Settings::rumble, range(0, 100, 10),
                                    percentOrOff));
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

    Category game{"Game", "Language and updates.", {}};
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
    out.push_back(game);
    return out;
}

}  // namespace

const std::vector<Category>& categories() {
    static const std::vector<Category> all = build();
    return all;
}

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
            if (item.kind == Kind::Action || (item.enabled && !item.enabled())) continue;
            item.set(st, item.current(defaults));
            if (item.applied) item.applied();
        }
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
    texts.insert("30 (multiplayer)");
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
    for (const Category& category : categories()) {
        add(category.help);
        for (const Item& item : category.items) add(item.help);
    }
    return {lines.begin(), lines.end()};
}

}  // namespace tz::host::recomp_options
