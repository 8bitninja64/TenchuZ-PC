// Options > Recomp Settings: the recomp's settings inside the game's own Options screen
// ("Game Settings"), drawn and driven like the game's own pages.
//
// The game's Options screen is the "Option" task (update sub_82401038, draw sub_82400888).
// Everything it shows is a 52-byte sprite record drawn by sub_823FB6C0(object, texture set,
// record): {x, y, w, h (1280x720 units), u, v, uw, vh, texture index, ARGB color, depth,
// blend 0x00010003, visible}. Object fields: +84 25 fixed records (#17 red brush behind the
// selected entry, #18 its drop shadow, #19.. the left entries, #23 help text), +1384 the right
// panel's records (count +4348), +3828 seven more while +4360 is set, +4280 the kunai cursor
// (its own task), +4308 context, +4312 state (1 = left list), +4316 texture set of
// option.xpr, +4320 left index, +4324 left entry count (4, or 3 without Save Settings).
// The kunai sits at base (+204, +208) + step (+212) * index (+236), set by sub_823FB8F8.
//
// Recomp Settings is a fifth left entry the game does not know about. While it is selected
// (or its page is open) the game stays on its last entry with neutral controls (the input
// table is cleared before the Option task reads it); this file draws the entry, its page and
// help with the game's own sprite call, using the game's textures (brush, check mark, On/Off)
// and one more texture set of our own words ("RECOMPOPT", host/native_text.h) registered
// through the game's own loader sub_823B6608. Sounds are the game's (sub_8228AC90).
// Settings come from host/recomp_options.h (the same Settings and TenchuZ.ini as F1/Esc).
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "guest/host.h"
#include "host/native_text.h"
#include "host/recomp_options.h"
#include "kernel/mod_manager.h"

#include <algorithm>
#include <cstring>
#include <memory>

using namespace tz;

namespace {

namespace text = tz::host::native_text;
namespace options = tz::host::recomp_options;

// Game functions.
constexpr uint32_t kDrawSprite = 0x823FB6C0;    // (object, texture set, record)
constexpr uint32_t kKunaiIndex = 0x823FB8F8;    // (kunai, index, force)
constexpr uint32_t kPlaySound = 0x8228AC90;     // (sound id, 0)
constexpr uint32_t kFindTextures = 0x823B5D80;  // (name, 0) -> set or -1
constexpr uint32_t kAddTextures = 0x823B6608;   // (XPR2 file, size, name) -> set

// Input table: per controller 192 bytes; held +12, pressed +16, released +20, repeating +24.
constexpr uint32_t kPads = 0x82B57470;
constexpr uint32_t kA = 0x1000, kB = 0x2000, kBack = 0x20, kStart = 0x10;
constexpr uint32_t kUp = 0x01000000, kDown = 0x02000000, kLeft = 0x04000000, kRight = 0x08000000;

// The game's sounds in its menus.
constexpr uint32_t kSoundMove = 138, kSoundChange = 2230, kSoundOk = 220, kSoundBack = 2228;

// Layout in 1280x720 units, from the game's own records.
constexpr float kEntryX = 125;  // left entries (#19..), 256x64 cells
// The board has room for four entries at the game's spacing (56-60); with ours they are 50 apart.
constexpr float kListTop = 205, kListStep = 50;
constexpr float kRowLabelX = 550, kRowY = 216, kRowStep = 54;
constexpr float kValueOn = 868, kValueOff = 988, kValueCenter = 992;
constexpr float kKunaiPageX = 464, kKunaiPageY = 160;
constexpr int kVisibleRows = 5;
constexpr uint32_t kBlend = 0x00010003;
constexpr uint32_t kWhite = 0xFFFFFFFF, kBlack = 0xFF000000;

struct Pads {
    uint32_t pressed = 0, repeat = 0;
};

struct State {
    uint32_t object = 0;    // the Option task the state belongs to
    int32_t textures = -1;  // our texture set
    bool entry = false;     // Recomp Settings selected in the left list
    int page = -1;          // -1 closed, 0 categories, 1 rows of `category`
    int category = 0, categoryCursor = 0;
    int cursor = 0, top = 0;
    uint32_t kunaiSaved[4] = {};  // base x, base y, step, vertical of the left list
    float restY[8] = {};          // the game's own y of each left entry (captured in state 1)
    float kunaiY = 0;             // the game's own kunai base y for the left list
    bool captured = false;
    int confirming = -1;          // row whose first A was taken (Reset, Restart Now, confirmed actions)
    int resultRow = -1;           // row showing its action's result as help
    uint32_t record = 0;          // scratch sprite record in guest memory
    uint32_t name = 0;            // "RECOMPOPT" in guest memory
} g;

uint32_t bits(float value) {
    uint32_t result;
    std::memcpy(&result, &value, 4);
    return result;
}
float real(uint32_t value) {
    float result;
    std::memcpy(&result, &value, 4);
    return result;
}

uint32_t recordAt(uint32_t object, int index) { return object + 84 + 52 * uint32_t(index); }

// The words atlas: built once (a system font is needed; without one the entry is not offered).
const text::Atlas* atlas() {
    static const std::unique_ptr<text::Atlas> instance = [] {
        auto result = std::make_unique<text::Atlas>();
        // The game's own lettering (its name-entry alphabet); the system font fills in the few
        // characters that alphabet lacks, or everything when the disc's letters cannot be read.
        const bool font = result->loadFont();
        const bool letters = result->loadGameLetters(mods::gameAccess().read);
        if (!font && !letters) {
            logf("[options] no font found: Options > Recomp Settings is not offered (F1/Esc has every setting)");
            return std::unique_ptr<text::Atlas>();
        }
        // A word that does not fit is drawn as nothing: name each one in the log.
        bool fits = true;
        auto need = [&](bool placed, const std::string& what) {
            if (!placed) logf("[options] no room for \"%s\"", what.c_str());
            fits &= placed;
        };
        for (char direction : {'<', '>', '^', 'v'}) need(result->addArrow(direction, 22), std::string(1, direction));
        need(result->add(text::Style::Heading, options::entryLabel(), 250), options::entryLabel());
        for (const std::string& row : options::rowTexts()) need(result->add(text::Style::Row, row, 300), row);
        for (const std::string& line : options::helpLines()) need(result->add(text::Style::Help, line, 500), line);
        logf("[options] menu words from %s%s", letters ? "the game's alphabet (pausemenu_lobby.xpr save3)" : result->fontPath().c_str(),
             fits ? "" : " (atlas full: words missing)");
        return result;
    }();
    return instance.get();
}

// Words are drawn twice, `step` apart, with a system font (thinner than the game's lettering);
// once with the game's own letters.
std::vector<float> boldSteps(float step) {
    if (atlas() && atlas()->gameLetters()) return {0.0f};
    return {0.0f, step};
}

// Our texture set: found by name, or registered once through the game's own XPR2 loader.
int32_t ourTextures() {
    if (!g.name) {
        g.name = memory->allocateKernel(16);
        std::memcpy(memory->host(g.name), "RECOMPOPT", 10);
        g.record = memory->allocateKernel(64);
    }
    int32_t set = int32_t(callGuest(kFindTextures, {g.name, 0}));
    if (set >= 0) return set;
    const std::vector<uint8_t> file = atlas()->xpr2("recomp_words");
    const uint32_t buffer = memory->allocateVirtual(uint32_t(file.size()));
    if (!buffer) return -1;
    std::memcpy(memory->host(buffer), file.data(), file.size());
    set = int32_t(callGuest(kAddTextures, {buffer, file.size(), g.name}));
    memory->free(buffer);
    logf("[options] Recomp Settings words registered as texture set %d", set);
    return set;
}

void sound(uint32_t id) { callGuest(kPlaySound, {id, 0}); }

Pads readPads() {
    Pads pads;
    for (uint32_t pad = 0; pad < 4; ++pad) {
        pads.pressed |= load32(kPads + pad * 192 + 16);
        pads.repeat |= load32(kPads + pad * 192 + 24);
    }
    return pads;
}

// No new presses for the rest of this frame (the Option task reads the table after this). Held
// buttons (+12) stay: the next poll derives presses from them, and clearing them made every press
// arrive twice.
void maskPads() {
    for (uint32_t pad = 0; pad < 4; ++pad)
        for (uint32_t offset = 16; offset <= 24; offset += 4) store32(kPads + pad * 192 + offset, 0);
}

// ---- Sprites ---------------------------------------------------------------------------

void sprite(uint32_t object, int32_t set, uint32_t texture, float x, float y, float w, float h, float u, float v,
            float uw, float vh, uint32_t color, uint32_t depth) {
    const uint32_t r = g.record;
    const float values[8] = {x, y, w, h, u, v, uw, vh};
    for (int i = 0; i < 8; ++i) store32(r + 4 * i, bits(values[i]));
    store32(r + 32, texture);
    store32(r + 36, color);
    store32(r + 40, depth);
    store32(r + 44, kBlend);
    store32(r + 48, 1);
    callGuest(kDrawSprite, {object, uint32_t(set), r});
}

// One of our words at (x, y), its own size.
float word(uint32_t object, text::Style style, const std::string& words, float x, float y, uint32_t color,
           uint32_t depth, bool centered = false) {
    const text::Glyphs* glyphs = atlas()->find(style, words);
    if (!glyphs) return 0;
    if (centered) x -= glyphs->w * 0.5f;
    constexpr float k = 1.0f / text::Atlas::kSize, kv = 1.0f / text::Atlas::kHeight;
    sprite(object, g.textures, 0, x, y, float(glyphs->w), float(glyphs->h), glyphs->x * k, glyphs->y * kv,
           glyphs->w * k, glyphs->h * kv, color, depth);
    return float(glyphs->w);
}

void arrow(uint32_t object, char direction, float x, float y, uint32_t color, uint32_t depth) {
    const text::Glyphs* glyphs = atlas()->arrow(direction);
    if (!glyphs) return;
    constexpr float k = 1.0f / text::Atlas::kSize, kv = 1.0f / text::Atlas::kHeight;
    sprite(object, g.textures, 0, x, y, float(glyphs->w), float(glyphs->h), glyphs->x * k, glyphs->y * kv,
           glyphs->w * k, glyphs->h * kv, color, depth);
}

// The game's own pieces from option.xpr (texture set at +4316).
void brush(uint32_t object, float x, float y, uint32_t depth) {
    sprite(object, int32_t(load32(object + 4316)), 3, x, y, 192, 64, 0.0f, 0.84375f, 0.375f, 0.125f, kWhite, depth);
}
void check(uint32_t object, float x, float y, uint32_t depth) {
    sprite(object, int32_t(load32(object + 4316)), 3, x, y, 96, 96, 0.8125f, 0.375f, 0.1875f, 0.1875f, kWhite, depth);
}
void onOff(uint32_t object, bool off, float x, float y, uint32_t color, uint32_t depth) {
    sprite(object, int32_t(load32(object + 4316)), 4, x, y, 128, 36, off ? 0.25f : 0.0f, 0.5625f, 0.25f, 0.0703125f,
           color, depth);
}

// ---- The page ----------------------------------------------------------------------------

// What the page lists: the categories (page 0) or the rows of one (page 1), then Restart Now
// while a change waits for a restart, then (page 0) Reset to Defaults.
enum class RowKind { Category, Item, Restart, Reset };
struct Row {
    RowKind kind;
    int index;
};

std::vector<Row> pageRows() {
    std::vector<Row> rows;
    const auto& categories = options::categories();
    const int count = g.page == 1 ? int(categories[size_t(g.category)].items.size()) : int(categories.size());
    for (int i = 0; i < count; ++i) rows.push_back({g.page == 1 ? RowKind::Item : RowKind::Category, i});
    if (options::restartPending()) rows.push_back({RowKind::Restart, 0});
    if (g.page == 0) rows.push_back({RowKind::Reset, 0});
    return rows;
}

const options::Item& itemAt(int index) { return options::categories()[size_t(g.category)].items[size_t(index)]; }

std::string helpText() {
    if (g.page < 0) return options::entryHelp();
    const std::vector<Row> rows = pageRows();
    const Row row = rows[size_t(std::clamp(g.cursor, 0, int(rows.size()) - 1))];
    const bool confirming = g.confirming == g.cursor;
    switch (row.kind) {
    case RowKind::Category: return options::categories()[size_t(row.index)].help;
    case RowKind::Restart: return confirming ? options::restartConfirmHelp() : options::restartHelp();
    case RowKind::Reset:
        return confirming ? "Press A again to restore every Recomp Setting.\nAny other button cancels."
                          : "Every Recomp Setting back to its default.\nPress A to restore every Recomp Setting.";
    case RowKind::Item: break;
    }
    const options::Item& item = itemAt(row.index);
    if (confirming) return options::confirmHelp();
    if (g.resultRow == g.cursor && item.result) return item.result();
    return item.help;
}

void drawHelp(uint32_t object, const std::string& help) {
    std::vector<std::string> lines;
    for (size_t start = 0;;) {
        const size_t end = help.find('\n', start);
        lines.push_back(help.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    float y = lines.size() > 1 ? 558.0f : 574.0f;
    for (const std::string& line : lines) {
        for (float bold : boldSteps(1.0f)) word(object, text::Style::Help, line, 640 + bold, y, kBlack, 0xF5, true);
        y += 33;
    }
}

void drawRows(uint32_t object) {
    const auto& categories = options::categories();
    const std::vector<Row> list = pageRows();
    const int rows = int(list.size());
    const bool focused = g.page >= 0;
    const tz::host::Settings& st = tz::host::settings();
    for (int i = g.top; i < std::min(rows, g.top + kVisibleRows); ++i) {
        const float y = kRowY + kRowStep * float(i - g.top);
        const bool here = focused && i == g.cursor;
        const Row row = list[size_t(i)];
        std::string label;
        const options::Item* item = nullptr;
        switch (row.kind) {
        case RowKind::Category: label = categories[size_t(row.index)].label; break;
        case RowKind::Item: item = &itemAt(row.index), label = item->label; break;
        case RowKind::Restart: label = options::restartLabel(); break;
        case RowKind::Reset: label = "Reset to Defaults"; break;
        }
        for (float bold : boldSteps(1.0f)) {
            if (here) word(object, text::Style::Row, label, kRowLabelX + 2 + bold, y + 2, kBlack, 0x10E);
            word(object, text::Style::Row, label, kRowLabelX + bold, y, here ? kWhite : kBlack, 0x118);
        }
        if (here) brush(object, kRowLabelX - 28, y - 9, 0x104);
        if (!item || item->kind == options::Item::Kind::Action) continue;
        const int current = item->current(st);
        const bool enabled = !item->enabled || item->enabled();
        if (item->kind == options::Item::Kind::Toggle) {
            for (int choice = 0; choice < 2; ++choice) {
                const float x = choice ? kValueOff : kValueOn;
                const bool chosen = enabled && choice == current;
                if (chosen) check(object, x + 10, y - 36, 0x14A);
                onOff(object, choice == 1, x, y, chosen ? kWhite : kBlack, 0x172);
            }
            continue;
        }
        const std::string value =
            enabled || item->disabledText.empty() ? item->choices[size_t(current)] : item->disabledText;
        float width = 0;
        for (float bold : boldSteps(1.0f))
            width = word(object, text::Style::Row, value, kValueCenter + bold, y, enabled ? kWhite : kBlack, 0x172, true);
        if (enabled) check(object, kValueCenter - 38, y - 36, 0x14A);
        if (here && enabled) {
            arrow(object, '<', kValueCenter - width * 0.5f - 30, y + 7, kBlack, 0x172);
            arrow(object, '>', kValueCenter + width * 0.5f + 8, y + 7, kBlack, 0x172);
        }
    }
    if (g.top > 0) arrow(object, '^', 700, 192, kBlack, 0x172);
    if (g.top + kVisibleRows < rows) arrow(object, 'v', 700, 486, kBlack, 0x172);
}

// ---- Navigation ----------------------------------------------------------------------------

uint32_t kunai(uint32_t object) { return load32(object + 4280); }

void openPage(uint32_t object) {
    const uint32_t k = kunai(object);
    g.kunaiSaved[0] = load32(k + 204);
    g.kunaiSaved[1] = load32(k + 208);
    g.kunaiSaved[2] = load32(k + 212);
    g.kunaiSaved[3] = load32(k + 232);
    store32(k + 204, bits(kKunaiPageX));
    store32(k + 208, bits(kKunaiPageY));
    store32(k + 212, bits(kRowStep));
    store32(k + 232, 1);
    g.page = 0;
    g.cursor = g.top = 0;
    callGuest(kKunaiIndex, {k, 0, 1});
}

void closePage(uint32_t object) {
    const uint32_t k = kunai(object);
    store32(k + 204, g.kunaiSaved[0]);
    store32(k + 208, g.kunaiSaved[1]);
    store32(k + 212, g.kunaiSaved[2]);
    store32(k + 232, g.kunaiSaved[3]);
    g.page = -1;
    callGuest(kKunaiIndex, {k, load32(object + 4324), 1});
}

void scrollToCursor() {
    if (g.cursor < g.top) g.top = g.cursor;
    if (g.cursor >= g.top + kVisibleRows) g.top = g.cursor - kVisibleRows + 1;
}

void pageInput(uint32_t object, const Pads& pads) {
    const std::vector<Row> list = pageRows();
    const int rows = int(list.size());
    if (g.cursor >= rows) g.cursor = rows - 1, scrollToCursor();  // Restart Now went away
    // Reset, Restart Now and actions that change the save ask first, like the game's own
    // "Restore all defaults": A again confirms, anything else cancels.
    if (g.confirming >= 0 && (pads.pressed | pads.repeat) && !(pads.pressed & kA)) {
        g.confirming = -1;
        sound(kSoundBack);
        return;
    }
    if (pads.pressed & kB) {
        sound(kSoundBack);
        g.resultRow = -1;
        if (g.page == 1) {
            g.page = 0;
            g.cursor = g.categoryCursor;
            g.top = 0;
            scrollToCursor();
        } else {
            closePage(object);
        }
        return;
    }
    if (pads.repeat & (kUp | kDown)) {
        g.cursor = (g.cursor + ((pads.repeat & kUp) ? rows - 1 : 1)) % rows;
        g.resultRow = -1;
        scrollToCursor();
        sound(kSoundMove);
        return;
    }
    const Row row = list[size_t(g.cursor)];
    const bool a = (pads.pressed & kA) != 0;
    auto confirmFirst = [&] {  // true when this A only asked
        if (g.confirming == g.cursor) {
            g.confirming = -1;
            return false;
        }
        g.confirming = g.cursor;
        sound(kSoundOk);
        return true;
    };
    switch (row.kind) {
    case RowKind::Category:
        if (!a) return;
        sound(kSoundOk);
        g.categoryCursor = g.cursor;
        g.category = row.index;
        g.page = 1;
        g.cursor = g.top = 0;
        callGuest(kKunaiIndex, {kunai(object), 0, 1});
        return;
    case RowKind::Reset:
        if (!a || confirmFirst()) return;
        sound(kSoundOk);
        options::resetToDefaults();
        logf("[options] Recomp Settings reset to defaults");
        return;
    case RowKind::Restart:
        if (!a || confirmFirst()) return;
        sound(kSoundOk);
        logf("[options] restarting the game for changed settings");
        if (!options::restartNow()) logf("[options] the restart failed");
        return;
    case RowKind::Item: break;
    }
    const options::Item& item = itemAt(row.index);
    if (item.kind == options::Item::Kind::Action) {
        if (!a || (item.confirm && confirmFirst())) return;
        sound(kSoundOk);
        item.action();
        g.resultRow = g.cursor;
        logf("[options] %s", item.label.c_str());
        return;
    }
    const int current = item.current(tz::host::settings());
    int wanted = current;
    if (pads.repeat & kLeft) wanted = current - 1;
    if (pads.repeat & kRight) wanted = current + 1;
    if (a && item.kind == options::Item::Kind::Toggle) wanted = 1 - current;
    if (wanted != current && options::choose(item, wanted)) {
        sound(kSoundChange);
        logf("[options] %s = %s (saved)", item.label.c_str(), item.choices[size_t(item.current(tz::host::settings()))].c_str());
    }
}

// The left list (state 1): moving onto and off our entry, opening its page.
void leftListInput(uint32_t object) {
    const Pads pads = readPads();
    const int32_t count = int32_t(load32(object + 4324));
    const int32_t index = int32_t(load32(object + 4320));
    if (g.page >= 0) {
        maskPads();
        pageInput(object, pads);
        return;
    }
    if (!g.entry) {
        if ((index == count - 1 && (pads.repeat & kDown)) || (index == 0 && (pads.repeat & kUp))) {
            maskPads();
            g.entry = true;
            store32(object + 4320, uint32_t(count - 1));
            sound(kSoundMove);
        }
        return;
    }
    // B (leave Options), Back (the game's Restore all defaults) and Start go to the game.
    if (pads.pressed & (kB | kBack | kStart)) {
        g.entry = false;
        return;
    }
    maskPads();
    if (pads.repeat & (kUp | kDown)) {
        g.entry = false;
        store32(object + 4320, (pads.repeat & kUp) ? uint32_t(count - 1) : 0);
        sound(kSoundMove);
    } else if (pads.pressed & kA) {
        sound(kSoundOk);
        openPage(object);
    }
}

// The game's resting layout of the left list, once per Option task (records hold the game's own
// values outside our draw override, which restores everything it moves).
void captureLayout(uint32_t object) {
    if (g.captured || g.page >= 0) return;
    const int32_t count = int32_t(load32(object + 4324));
    if (count <= 0 || count > 8) return;
    for (int i = 0; i < count; ++i) g.restY[i] = real(load32(recordAt(object, 19 + i) + 4));
    g.kunaiY = real(load32(kunai(object) + 208));
    g.captured = true;
}

bool ready(uint32_t object) {
    if (!atlas() || int32_t(load32(object + 4316)) < 0) return false;
    if (g.object != object) {
        State fresh;
        fresh.textures = ourTextures();  // allocates g.record and g.name the first time
        fresh.object = object;
        fresh.record = g.record;
        fresh.name = g.name;
        g = fresh;
    }
    return g.textures >= 0;
}

}  // namespace

// Option task update.
TZ_OVERRIDE(82401038) {
    const uint32_t object = ctx.r3.u32;
    if (ready(object)) {
        if (load32(object + 4312) == 1) {
            captureLayout(object);
            leftListInput(object);
            if (g.page < 0 && g.captured) {  // the kunai follows the respaced list
                const uint32_t k = kunai(object);
                store32(k + 208, bits(g.kunaiY + kListTop - g.restY[0]));
                store32(k + 212, bits(kListStep));
            }
        } else {
            g.entry = false, g.page = -1;
        }
    }
    __imp__sub_82401038(ctx, base);
}

// Option task draw: the game's records (adjusted while our entry is selected), then ours.
TZ_OVERRIDE(82400888) {
    const uint32_t object = ctx.r3.u32;
    if (object != g.object || g.textures < 0) return __imp__sub_82400888(ctx, base);
    const bool ours = g.entry || g.page >= 0;
    const int32_t count = int32_t(load32(object + 4324));
    if (!g.captured || count <= 0 || count > 8) return __imp__sub_82400888(ctx, base);
    const uint32_t last = recordAt(object, 19 + count - 1);  // the game's last left entry
    // Each entry moves from its resting y to the respaced one (animations keep their offsets).
    auto shift = [&](int i) { return kListTop + kListStep * float(i) - g.restY[i]; };
    const float entryY = real(load32(last + 4)) + shift(count - 1) + kListStep;
    struct Saved {
        uint32_t address, value;
    };
    Saved saved[24];
    int savedCount = 0;
    auto set = [&](uint32_t address, uint32_t value) {
        saved[savedCount++] = {address, load32(address)};
        store32(address, value);
    };
    // The brush (#17) and the selected entry's shadow (#18) sit at the selected entry.
    const int32_t selected = int32_t(load32(object + 4320));
    const float selectedShift = shift(std::clamp(selected, 0, int32_t(count - 1)));
    for (int i = 0; i < count; ++i) {
        const uint32_t y = recordAt(object, 19 + i) + 4;
        set(y, bits(real(load32(y)) + shift(i)));
    }
    if (!ours) {
        for (int r : {17, 18}) set(recordAt(object, r) + 4, bits(real(load32(recordAt(object, r) + 4)) + selectedShift));
    } else {
        const uint32_t highlight = recordAt(object, 17);
        set(last + 36, load32(last + 36) & 0xFF000000);  // the game's entry back to black
        set(highlight + 4, bits(entryY + real(load32(highlight + 4)) - g.restY[count - 1]));
        set(recordAt(object, 18) + 48, 0);  // its drop shadow
        set(recordAt(object, 23) + 48, 0);  // its help text
        set(object + 4348, 0);              // its right panel
        set(object + 4360, 0);
        if (g.page >= 0) {
            set(recordAt(object, 15) + 48, 0);  // "Back: Restore all defaults" does nothing here
            set(recordAt(object, 16) + 48, 0);
        }
    }
    __imp__sub_82400888(ctx, base);
    while (savedCount) {
        --savedCount;
        store32(saved[savedCount].address, saved[savedCount].value);
    }
    // The left entry, always (black unless selected; selected: white over a drop shadow).
    const text::Glyphs* entry = atlas()->find(text::Style::Heading, options::entryLabel());
    const float x = kEntryX + (256 - (entry ? entry->w : 0)) * 0.5f;
    for (float bold : boldSteps(1.5f)) {
        if (ours) word(object, text::Style::Heading, options::entryLabel(), x + 3 + bold, entryY + 3, kBlack, 0xE7);
        word(object, text::Style::Heading, options::entryLabel(), x + bold, entryY, ours ? kWhite : kBlack, 0xE8);
    }
    if (!ours || load32(object + 4312) != 1) return;
    drawRows(object);
    drawHelp(object, helpText());
}

// Kunai cursor position: our entry or row while they are selected.
TZ_OVERRIDE(823FB8F8) {
    if (g.object && ctx.r3.u32 == load32(g.object + 4280)) {
        if (g.page >= 0) ctx.r4.u64 = uint64_t(g.cursor - g.top);
        else if (g.entry) ctx.r4.u64 = load32(g.object + 4324);
    }
    __imp__sub_823FB8F8(ctx, base);
}
