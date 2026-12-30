// Menu words for the game's own menus: rasterized with stb_truetype (from Dear ImGui's copy)
// into a coverage atlas, then encoded like the game's menu textures (DXT5, white, coverage in
// alpha; Xenos 2D tiling; 8-in-16 endian) inside an XPR2 bundle (see native_text.h).
#include "host/native_text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "imstb_truetype.h"

namespace tz::host::native_text {
namespace {

// Font size per style: the cell height in units and how much of it the letters fill.
// cell: height of a word's image; fill: the font's ascent-descent band as part of it; cap: when
// set, capitals are this part of the cell instead (script fonts have a tall band and small
// letters), as long as the band still fits the cell.
struct Metrics {
    int cell;
    float fill;
    float cap;
};
Metrics metrics(Style style) {
    switch (style) {
    case Style::Heading: return {64, 0.78f, 0};
    case Style::Row: return {36, 0.98f, 0.5f};
    case Style::Help: return {40, 0.98f, 0.46f};
    }
    return {36, 0.9f, 0};
}

// Capital height in units with the game's letters, per style: the game's own words in Options
// (opt_02 row labels, opt_04 left labels) drawn at 1280x720.
float gameCap(Style style) {
    switch (style) {
    case Style::Heading: return 35;
    case Style::Row: return 24;
    case Style::Help: return 22;
    }
    return 16;
}

uint32_t get32be(const std::vector<uint8_t>& d, size_t at) {
    return uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | d[at + 3];
}

// Bilinear coverage of a letter at source position (x, y), 0 outside.
float sampleLetter(const Atlas::Letter& l, float x, float y) {
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const float fx = x - x0, fy = y - y0;
    auto at = [&](int px, int py) -> float {
        return px < 0 || py < 0 || px >= l.w || py >= l.h ? 0.0f : l.alpha[size_t(py) * l.w + px];
    };
    return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
}

std::string key(Style style, const std::string& text) { return char('0' + int(style)) + text; }

// UTF-8 to code points (menu text is ASCII plus a few symbols).
std::vector<int> codepoints(const std::string& text) {
    std::vector<int> out;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = text[i];
        int cp = c, extra = 0;
        if (c >= 0xF0) cp = c & 7, extra = 3;
        else if (c >= 0xE0) cp = c & 15, extra = 2;
        else if (c >= 0xC0) cp = c & 31, extra = 1;
        ++i;
        for (; extra && i < text.size(); --extra, ++i) cp = cp << 6 | (text[i] & 63);
        out.push_back(cp);
    }
    return out;
}

void put16le(uint8_t* p, uint16_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }
void put32be(std::vector<uint8_t>& d, size_t at, uint32_t v) {
    d[at] = uint8_t(v >> 24), d[at + 1] = uint8_t(v >> 16), d[at + 2] = uint8_t(v >> 8), d[at + 3] = uint8_t(v);
}

}  // namespace

uint32_t tiledOffset(uint32_t x, uint32_t y, uint32_t widthInBlocks, uint32_t logBpp) {
    const uint32_t alignedWidth = (widthInBlocks + 31) & ~31u;
    const uint32_t macro = ((x >> 5) + (y >> 5) * (alignedWidth >> 5)) << (logBpp + 7);
    const uint32_t micro = ((x & 7) + ((y & 6) << 2)) << logBpp;
    const uint32_t offset = macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 8) << (3 + logBpp)) + ((y & 1) << 4);
    return (((offset & ~511u) << 3) + ((offset & 448) << 2) + (offset & 63) + ((y & 16) << 7) +
            (((((y & 8) >> 2) + (x >> 3)) & 3) << 6)) >> logBpp;
}

void encodeAlphaBlock(const uint8_t coverage[16], uint8_t out[16]) {
    // Alpha: endpoints 255 and 0 (eight-level mode); palette index per pixel, 3 bits each.
    static const uint8_t levels[8] = {255, 0, 219, 182, 146, 109, 73, 36};
    out[0] = 255;
    out[1] = 0;
    uint64_t bits = 0;
    for (int i = 0; i < 16; ++i) {
        int best = 0, error = 256;
        for (int j = 0; j < 8; ++j) {
            const int e = std::abs(int(levels[j]) - coverage[i]);
            if (e < error) best = j, error = e;
        }
        bits |= uint64_t(best) << (3 * i);
    }
    for (int i = 0; i < 6; ++i) out[2 + i] = uint8_t(bits >> (8 * i));
    // Color: white for every pixel (both endpoints white, indices 0).
    put16le(out + 8, 0xFFFF);
    put16le(out + 10, 0xFFFF);
    std::memset(out + 12, 0, 4);
}

bool xpr2Alpha(const std::vector<uint8_t>& file, const std::string& name, int& width, int& height,
               std::vector<uint8_t>& alpha) {
    std::vector<uint8_t> rgba;
    if (!xpr2Image(file, name, width, height, rgba)) return false;
    alpha.resize(rgba.size() / 4);
    for (size_t i = 0; i < alpha.size(); ++i) alpha[i] = rgba[i * 4 + 3];
    return true;
}

bool xpr2Image(const std::vector<uint8_t>& file, const std::string& name, int& width, int& height,
               std::vector<uint8_t>& rgba) {
    if (file.size() < 16 || std::memcmp(file.data(), "XPR2", 4) != 0) return false;
    const size_t dataStart = 12 + size_t(get32be(file, 4));
    const uint32_t count = get32be(file, 12);
    for (uint32_t i = 0; i < count && 16 + 16 * size_t(i + 1) <= file.size(); ++i) {
        const size_t entry = 16 + 16 * size_t(i);
        if (std::memcmp(&file[entry], "TX2D", 4) != 0) continue;
        const size_t header = 12 + size_t(get32be(file, entry + 4)), nameAt = 12 + size_t(get32be(file, entry + 12));
        if (header + 52 > file.size() || nameAt >= file.size()) continue;
        std::string entryName;
        for (size_t c = nameAt; c < file.size() && file[c]; ++c) entryName += char(file[c]);
        if (entryName != name) continue;
        uint32_t w[6];
        for (int k = 0; k < 6; ++k) w[k] = get32be(file, header + 28 + 4 * size_t(k));
        if ((w[1] & 63) != 20) return false;  // DXT4/5 only
        const uint32_t endian = (w[1] >> 6) & 3, base = w[1] & ~0xFFFu;
        width = int((w[2] & 0x1FFF) + 1);
        height = int(((w[2] >> 13) & 0x1FFF) + 1);
        const bool tiled = (w[0] >> 31) != 0;
        const uint32_t blocksWide = uint32_t(width + 3) / 4, blocksHigh = uint32_t(height + 3) / 4;
        const uint32_t pitchBlocks = std::max(((w[0] >> 22) & 0x1FF) * 32 / 4, blocksWide);
        rgba.assign(size_t(width) * height * 4, 0);
        for (uint32_t by = 0; by < blocksHigh; ++by)
            for (uint32_t bx = 0; bx < blocksWide; ++bx) {
                const size_t at = dataStart + base +
                                  (tiled ? size_t(tiledOffset(bx, by, pitchBlocks, 4)) : size_t(by) * pitchBlocks + bx) * 16;
                if (at + 16 > file.size()) return false;
                uint8_t b[16];
                std::memcpy(b, &file[at], 16);
                if (endian == 1 || endian == 3) {
                    for (int k = 0; k < 16; k += 2) std::swap(b[k], b[k + 1]);
                }
                if (endian == 2 || endian == 3) {
                    for (int k = 0; k < 16; k += 4) std::swap(b[k], b[k + 2]), std::swap(b[k + 1], b[k + 3]);
                }
                const int a0 = b[0], a1 = b[1];
                int levels[8] = {a0, a1};
                if (a0 > a1) {
                    for (int k = 1; k < 7; ++k) levels[1 + k] = ((7 - k) * a0 + k * a1) / 7;
                } else {
                    for (int k = 1; k < 5; ++k) levels[1 + k] = ((5 - k) * a0 + k * a1) / 5;
                    levels[6] = 0, levels[7] = 255;
                }
                uint64_t bits = 0;
                for (int k = 0; k < 6; ++k) bits |= uint64_t(b[2 + k]) << (8 * k);
                // Colors: two 5:6:5 endpoints and two steps between them.
                int colors[4][3];
                for (int e = 0; e < 2; ++e) {
                    const int c = b[8 + 2 * e] | b[9 + 2 * e] << 8;
                    colors[e][0] = (c >> 11) * 255 / 31;
                    colors[e][1] = ((c >> 5) & 63) * 255 / 63;
                    colors[e][2] = (c & 31) * 255 / 31;
                }
                for (int c = 0; c < 3; ++c) {
                    colors[2][c] = (2 * colors[0][c] + colors[1][c]) / 3;
                    colors[3][c] = (colors[0][c] + 2 * colors[1][c]) / 3;
                }
                for (int k = 0; k < 16; ++k) {
                    const int x = int(bx * 4) + k % 4, y = int(by * 4) + k / 4;
                    if (x >= width || y >= height) continue;
                    uint8_t* pixel = &rgba[(size_t(y) * width + x) * 4];
                    const int* color = colors[(b[12 + k / 4] >> (2 * (k % 4))) & 3];
                    for (int c = 0; c < 3; ++c) pixel[c] = uint8_t(color[c]);
                    pixel[3] = uint8_t(levels[(bits >> (3 * k)) & 7]);
                }
            }
        return true;
    }
    return false;
}

bool Atlas::loadGameLetters(const ReadFile& read) {
    if (!read) return false;
    // One row of a fixed-grid sheet: 32-pixel columns, the letters in order, and the letter whose
    // bottom is the row's baseline.
    struct Row { int top, bottom; const char* letters; char reference; };
    auto cut = [](const std::vector<uint8_t>& a, int width, const Row& row, std::map<int, Letter>& out) {
        std::map<char, std::array<int, 4>> boxes;  // x0, y0, x1, y1 (exclusive)
        for (int c = 0; row.letters[c]; ++c) {
            int x0 = 1 << 20, y0 = 1 << 20, x1 = -1, y1 = -1;
            for (int y = row.top; y < row.bottom; ++y)
                for (int x = c * 32; x < c * 32 + 32 && x < width; ++x)
                    if (a[size_t(y) * width + x] > 24) x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x + 1), y1 = std::max(y1, y + 1);
            if (x1 > x0) boxes[row.letters[c]] = {x0, y0, x1, y1};
        }
        auto ref = boxes.find(row.reference);
        if (ref == boxes.end()) return false;
        const int baseline = ref->second[3];
        for (const auto& [ch, b] : boxes) {
            Letter l;
            l.w = b[2] - b[0], l.h = b[3] - b[1], l.above = baseline - b[1];
            l.alpha.resize(size_t(l.w) * l.h);
            for (int y = 0; y < l.h; ++y)
                std::memcpy(&l.alpha[size_t(y) * l.w], &a[size_t(b[1] + y) * width + b[0]], size_t(l.w));
            out[(unsigned char)ch] = std::move(l);
        }
        return true;
    };
    static const char* const folders[] = {"ENGLISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH"};
    std::vector<uint8_t> file, alpha;
    int w = 0, h = 0;
    bool found = false;
    for (const char* folder : folders)
        if (read(std::string("DATA/TEXTURE/") + folder + "/pausemenu_lobby.xpr", file) && xpr2Alpha(file, "save3", w, h, alpha)) {
            found = true;
            break;
        }
    if (!found || w < 512 || h < 240) return false;
    static const Row rows[] = {{0, 49, "ABCDEFGHIJKLMNOP", 'A'}, {49, 98, "QRSTUVWXYZ%()", 'T'},
                               {98, 147, "abcdefghijklmnop", 'a'}, {147, 194, "qrstuvwxyz", 'x'},
                               {194, 242, "0123456789:,-", '0'}};
    std::map<int, Letter> letters;
    for (const Row& row : rows)
        if (!cut(alpha, w, row, letters)) return false;
    if (!letters.count('H') || !letters.count('0')) return false;
    // '.' from the character-creation sheet (smaller letters), scaled to these digits.
    for (const char* folder : folders) {
        std::map<int, Letter> small;
        if (!read(std::string("DATA/TEXTURE/") + folder + "/chrmake.xpr", file) || !xpr2Alpha(file, "chm_04", w, h, alpha) ||
            !cut(alpha, w, {0, 32, "0123456789:.", '0'}, small) || !small.count('.'))
            continue;
        const Letter& dot = small['.'];
        const float f = float(letters['0'].above) / float(std::max(1, small['0'].above));
        Letter l;
        l.w = std::max(1, int(std::lround(dot.w * f))), l.h = std::max(1, int(std::lround(dot.h * f)));
        l.above = int(std::lround(dot.above * f));
        l.alpha.resize(size_t(l.w) * l.h);
        for (int y = 0; y < l.h; ++y)
            for (int x = 0; x < l.w; ++x)
                l.alpha[size_t(y) * l.w + x] = uint8_t(std::clamp(sampleLetter(dot, (x + 0.5f) / f - 0.5f, (y + 0.5f) / f - 0.5f), 0.0f, 255.0f));
        letters['.'] = std::move(l);
        break;
    }
    capHeight_ = float(letters['H'].above);
    letters_ = std::move(letters);
    return true;
}

const Atlas::Letter* Atlas::letter(int codepoint) {
    if (auto it = letters_.find(codepoint); it != letters_.end()) return &it->second;
    if (auto it = fallbackLetters_.find(codepoint); it != fallbackLetters_.end()) return &it->second;
    if (font_.empty()) return nullptr;
    stbtt_fontinfo info;
    stbtt_InitFont(&info, font_.data(), stbtt_GetFontOffsetForIndex(font_.data(), 0));
    int hx0, hy0, hx1, hy1;
    if (!stbtt_GetCodepointBox(&info, 'H', &hx0, &hy0, &hx1, &hy1) || hy1 <= hy0) return nullptr;
    const float scale = capHeight_ / float(hy1 - hy0);
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&info, codepoint, scale, scale, &x0, &y0, &x1, &y1);
    Letter l;
    l.w = x1 - x0, l.h = y1 - y0, l.above = -y0;
    if (l.w <= 0 || l.h <= 0) return nullptr;
    l.alpha.resize(size_t(l.w) * l.h);
    stbtt_MakeCodepointBitmap(&info, l.alpha.data(), l.w, l.h, l.w, scale, scale, codepoint);
    return &(fallbackLetters_[codepoint] = std::move(l));
}

bool Atlas::addGameLetters(Style style, const std::string& text, int maxWidth) {
    const Metrics m = metrics(style);
    const float cap = gameCap(style), s = cap / capHeight_;
    const float gap = capHeight_ * 0.1f, space = capHeight_ * 0.38f;  // source pixels
    const std::vector<int> cps = codepoints(text);
    float source = 0;
    for (size_t i = 0; i < cps.size(); ++i) {
        const Letter* l = cps[i] == ' ' ? nullptr : letter(cps[i]);
        source += l ? l->w : space;
        if (i + 1 < cps.size()) source += gap;
    }
    float narrow = 1;
    if (maxWidth > 0 && source * s > maxWidth - 4) narrow = (maxWidth - 4) / (source * s);
    Glyphs g;
    if (!place(int(std::ceil(source * s * narrow)) + 4, m.cell, g)) return false;
    // Capitals centered in the cell, unless descenders (about 0.3 of a capital) would leave it.
    const float baseline = std::min((m.cell + cap) * 0.5f, m.cell - cap * 0.3f - 1);
    float x = 2;
    for (size_t i = 0; i < cps.size(); ++i) {
        const Letter* l = cps[i] == ' ' ? nullptr : letter(cps[i]);
        if (l) {
            const float sx = s * narrow, left = g.x + x, top = g.y + baseline - l->above * s;
            const int px0 = int(std::floor(left)), px1 = int(std::ceil(left + l->w * sx));
            const int py0 = int(std::floor(top)), py1 = int(std::ceil(top + l->h * s));
            for (int py = py0; py < py1; ++py)
                for (int px = px0; px < px1; ++px) {
                    if (px < g.x || py < g.y || px >= g.x + g.w || py >= g.y + g.h) continue;
                    float sum = 0;  // 4x4 samples per pixel (the letters shrink about 2:1)
                    for (int j = 0; j < 4; ++j)
                        for (int k = 0; k < 4; ++k)
                            sum += sampleLetter(*l, (px + (k + 0.5f) / 4 - left) / sx - 0.5f, (py + (j + 0.5f) / 4 - top) / s - 0.5f);
                    uint8_t& dst = alpha_[size_t(py) * kSize + px];
                    dst = std::max(dst, uint8_t(std::clamp(sum / 16, 0.0f, 255.0f)));
                }
        }
        x += ((l ? l->w : space) + (i + 1 < cps.size() ? gap : 0)) * s * narrow;
    }
    entries_[key(style, text)] = g;
    return true;
}

bool Atlas::loadFont() {
    // The game's menu lettering is handwritten: Segoe Print is the closest system font on
    // Windows. Linux and Android have no such font everywhere; a plain sans is used there.
    static const char* const candidates[] = {
#ifdef _WIN32
        "C:/Windows/Fonts/segoepr.ttf", "C:/Windows/Fonts/Inkfree.ttf", "C:/Windows/Fonts/segoeui.ttf",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/NotoSans-Regular.ttf",
#endif
    };
    for (const char* path : candidates) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error)) continue;
        std::ifstream file(path, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        stbtt_fontinfo info;
        if (bytes.empty() || !stbtt_InitFont(&info, bytes.data(), stbtt_GetFontOffsetForIndex(bytes.data(), 0)))
            continue;
        font_ = std::move(bytes);
        fontPath_ = path;
        return true;
    }
    return false;
}

bool Atlas::place(int w, int h, Glyphs& out) {
    constexpr int kPad = 4;  // keeps neighbours out of each other's DXT blocks and filtering
    if (w + kPad > kSize) return false;
    const int height = (h + kPad + 3) & ~3;
    // The first row of this height with room left at its end: short words fill the gaps long
    // help lines leave (always starting a new row ran out of atlas and dropped words).
    auto shelf = std::find_if(shelves_.begin(), shelves_.end(),
                              [&](const Shelf& s) { return s.h == height && s.x + w + kPad <= kSize; });
    if (shelf == shelves_.end()) {
        const int y = shelves_.empty() ? 0 : shelves_.back().y + shelves_.back().h;
        if (y + height > kHeight) return false;
        shelf = shelves_.insert(shelves_.end(), Shelf{0, y, height});
    }
    out = {shelf->x, shelf->y, w, h};
    shelf->x += (w + kPad + 3) & ~3;
    return true;
}

bool Atlas::add(Style style, const std::string& text, int maxWidth) {
    const std::string id = key(style, text);
    if (entries_.count(id)) return true;
    if (!letters_.empty()) return addGameLetters(style, text, maxWidth);
    if (font_.empty()) return false;
    stbtt_fontinfo info;
    stbtt_InitFont(&info, font_.data(), stbtt_GetFontOffsetForIndex(font_.data(), 0));
    const Metrics m = metrics(style);
    int ascent, descent, gap;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    float scale = m.cell * m.fill / float(ascent - descent);
    int hx0, hy0, hx1, hy1;
    if (m.cap > 0 && stbtt_GetCodepointBox(&info, 'H', &hx0, &hy0, &hx1, &hy1) && hy1 > hy0)
        scale = std::min(scale, m.cell * m.cap / float(hy1 - hy0));
    const std::vector<int> cps = codepoints(text);
    auto measure = [&](float s) {
        float x = 0;
        for (size_t i = 0; i < cps.size(); ++i) {
            int advance, bearing;
            stbtt_GetCodepointHMetrics(&info, cps[i], &advance, &bearing);
            x += advance * s;
            if (i + 1 < cps.size()) x += stbtt_GetCodepointKernAdvance(&info, cps[i], cps[i + 1]) * s;
        }
        return x;
    };
    float width = measure(scale);
    if (maxWidth > 0 && width > maxWidth - 4) {
        scale *= (maxWidth - 4) / width;
        width = measure(scale);
    }
    Glyphs g;
    if (!place(int(std::ceil(width)) + 4, m.cell, g)) return false;
    // Baseline: the letters' ascent-descent band centered in the cell.
    const float band = (ascent - descent) * scale;
    const float baseline = (m.cell - band) * 0.5f + ascent * scale;
    float x = 2;
    for (size_t i = 0; i < cps.size(); ++i) {
        int advance, bearing, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&info, cps[i], &advance, &bearing);
        const float shift = x - std::floor(x);
        stbtt_GetCodepointBitmapBoxSubpixel(&info, cps[i], scale, scale, shift, 0, &x0, &y0, &x1, &y1);
        const int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            std::vector<uint8_t> bitmap(size_t(gw) * gh);
            stbtt_MakeCodepointBitmapSubpixel(&info, bitmap.data(), gw, gh, gw, scale, scale, shift, 0, cps[i]);
            const int ox = g.x + int(std::floor(x)) + x0, oy = g.y + int(std::lround(baseline)) + y0;
            for (int py = 0; py < gh; ++py)
                for (int px = 0; px < gw; ++px) {
                    const int ax = ox + px, ay = oy + py;
                    if (ax < g.x || ay < g.y || ax >= g.x + g.w || ay >= g.y + g.h) continue;
                    uint8_t& dst = alpha_[size_t(ay) * kSize + ax];
                    dst = std::max(dst, bitmap[size_t(py) * gw + px]);
                }
        }
        x += advance * scale;
        if (i + 1 < cps.size()) x += stbtt_GetCodepointKernAdvance(&info, cps[i], cps[i + 1]) * scale;
    }
    entries_[id] = g;
    return true;
}

bool Atlas::addArrow(char direction, int size) {
    const std::string id = std::string("A") + direction;
    if (entries_.count(id)) return true;
    Glyphs g;
    if (!place(size, size, g)) return false;
    // Anti-aliased by 4x4 supersampling.
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            int inside = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    float u = (x + (sx + 0.5f) / 4) / size, v = (y + (sy + 0.5f) / 4) / size;
                    // Canonical triangle pointing right: x from 0.2 to 0.8, half-height shrinks.
                    float a = u, b = v;
                    if (direction == '<') a = 1 - u;
                    if (direction == 'v') a = v, b = u;
                    if (direction == '^') a = 1 - v, b = u;
                    const float t = (a - 0.2f) / 0.6f;
                    if (t >= 0 && t <= 1 && std::fabs(b - 0.5f) <= 0.4f * (1 - t)) ++inside;
                }
            alpha_[size_t(g.y + y) * kSize + g.x + x] = uint8_t(inside * 255 / 16);
        }
    entries_[id] = g;
    return true;
}

const Glyphs* Atlas::find(Style style, const std::string& text) const {
    auto it = entries_.find(key(style, text));
    return it == entries_.end() ? nullptr : &it->second;
}

const Glyphs* Atlas::arrow(char direction) const {
    auto it = entries_.find(std::string("A") + direction);
    return it == entries_.end() ? nullptr : &it->second;
}

std::vector<uint8_t> Atlas::xpr2(const std::string& textureName) const {
    // Layout of the game's own menu bundles (DATA/TEXTURE/<language>/option.xpr): 12-byte
    // header, 0x800 bytes of resource headers, then the texture data.
    constexpr uint32_t kHeaderSize = 0x800;
    constexpr uint32_t kBlocks = kSize / 4;
    constexpr uint32_t kRows = kHeight / 4;
    constexpr uint32_t kDataSize = kBlocks * kRows * 16;
    std::vector<uint8_t> file(12 + kHeaderSize + kDataSize);
    std::memcpy(file.data(), "XPR2", 4);
    put32be(file, 4, kHeaderSize);
    put32be(file, 8, kDataSize);
    put32be(file, 12, 1);  // resources
    // Resource entry: type, header offset, header size, name offset (offsets from byte 12).
    std::memcpy(file.data() + 16, "TX2D", 4);
    put32be(file, 20, 0x20);
    put32be(file, 24, 52);
    put32be(file, 28, 0x20 + 52);
    // D3DTexture header (as option.xpr's): common, ref count, fences, flushes, then the
    // six-dword fetch constant: tiled 2D texture, pitch kSize / 32, DXT4/5 with 8-in-16 endian,
    // base offset 0 into the data, size kSize x kHeight, the game's swizzle and mip words.
    const size_t h = 12 + 0x20;
    put32be(file, h + 0, 3);
    put32be(file, h + 4, 1);
    put32be(file, h + 20, 0xFFFF0000);
    put32be(file, h + 24, 0xFFFF0000);
    put32be(file, h + 28, 0x80000002u | (uint32_t(kSize / 32) << 22));
    put32be(file, h + 32, 0x00000054);
    put32be(file, h + 36, uint32_t(kHeight - 1) << 13 | uint32_t(kSize - 1));
    put32be(file, h + 40, 0x00000D10);
    put32be(file, h + 44, 0);
    put32be(file, h + 48, 0x00000A00);
    const std::string name = textureName.substr(0, 15);
    std::memcpy(file.data() + 12 + 0x20 + 52, name.data(), name.size());
    // Texture data: DXT5 blocks in tiled order, each 16-bit pair byte-swapped (endian 1).
    uint8_t* data = file.data() + 12 + kHeaderSize;
    for (uint32_t by = 0; by < kRows; ++by)
        for (uint32_t bx = 0; bx < kBlocks; ++bx) {
            uint8_t coverage[16];
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x) coverage[y * 4 + x] = alpha_[size_t(by * 4 + y) * kSize + bx * 4 + x];
            uint8_t block[16];
            encodeAlphaBlock(coverage, block);
            for (int i = 0; i < 16; i += 2) std::swap(block[i], block[i + 1]);
            std::memcpy(data + size_t(tiledOffset(bx, by, kBlocks, 4)) * 16, block, 16);
        }
    return file;
}

}  // namespace tz::host::native_text
