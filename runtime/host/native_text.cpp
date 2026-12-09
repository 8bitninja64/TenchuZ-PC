// Menu words for the game's own menus: rasterized with stb_truetype (from Dear ImGui's copy)
// into a coverage atlas, then encoded like the game's menu textures (DXT5, white, coverage in
// alpha; Xenos 2D tiling; 8-in-16 endian) inside an XPR2 bundle (see native_text.h).
#include "host/native_text.h"

#include <algorithm>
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
    if (shelfX_ + w + kPad > kSize) shelfX_ = 0, shelfY_ += shelfH_, shelfH_ = 0;
    if (shelfY_ + h + kPad > kSize) return false;
    out = {shelfX_, shelfY_, w, h};
    shelfX_ += (w + kPad + 3) & ~3;
    shelfH_ = std::max(shelfH_, (h + kPad + 3) & ~3);
    return true;
}

bool Atlas::add(Style style, const std::string& text, int maxWidth) {
    if (font_.empty()) return false;
    const std::string id = key(style, text);
    if (entries_.count(id)) return true;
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
    constexpr uint32_t kDataSize = kBlocks * kBlocks * 16;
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
    // base offset 0 into the data, size kSize x kSize, the game's swizzle and mip words.
    const size_t h = 12 + 0x20;
    put32be(file, h + 0, 3);
    put32be(file, h + 4, 1);
    put32be(file, h + 20, 0xFFFF0000);
    put32be(file, h + 24, 0xFFFF0000);
    put32be(file, h + 28, 0x80000002u | (uint32_t(kSize / 32) << 22));
    put32be(file, h + 32, 0x00000054);
    put32be(file, h + 36, uint32_t(kSize - 1) << 13 | uint32_t(kSize - 1));
    put32be(file, h + 40, 0x00000D10);
    put32be(file, h + 44, 0);
    put32be(file, h + 48, 0x00000A00);
    const std::string name = textureName.substr(0, 15);
    std::memcpy(file.data() + 12 + 0x20 + 52, name.data(), name.size());
    // Texture data: DXT5 blocks in tiled order, each 16-bit pair byte-swapped (endian 1).
    uint8_t* data = file.data() + 12 + kHeaderSize;
    for (uint32_t by = 0; by < kBlocks; ++by)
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
