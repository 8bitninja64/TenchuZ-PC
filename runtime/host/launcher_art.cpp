#include "host/launcher_art.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <system_error>

namespace tz::host::launcher_art {
namespace {

using Bytes = std::vector<uint8_t>;
using Letter = native_text::Atlas::Letter;

void put16(Bytes& out, int value) {
    out.push_back(uint8_t(value >> 8));
    out.push_back(uint8_t(value));
}
void put32(Bytes& out, uint32_t value) {
    put16(out, int(value >> 16));
    put16(out, int(value & 0xFFFF));
}

uint32_t crc32(const uint8_t* data, size_t size) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = ~0u;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 255] ^ (crc >> 8);
    return ~crc;
}

void chunk(Bytes& out, const char* name, const Bytes& data) {
    put32(out, uint32_t(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), name, name + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc32(&out[start], out.size() - start));
}

// Complete or not at all: the launcher never sees half a file.
bool save(const std::filesystem::path& path, const Bytes& bytes) {
    if (bytes.empty()) return false;
    auto part = path;
    part += ".tmp";
    std::error_code error;
    {
        std::ofstream file(part, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        file.close();
        if (!file) {
            std::filesystem::remove(part, error);
            return false;
        }
    }
    std::filesystem::rename(part, path, error);
    return !error;
}

struct Point {
    float x, y;
};
using Contour = std::vector<Point>;

// The outlines of a letter at half coverage, between pixel centers. Seen on screen they run
// clockwise around ink and counterclockwise around holes, as TrueType wants them.
std::vector<Contour> outlines(const Letter& letter) {
    const int w = letter.w + 2, h = letter.h + 2;  // an empty border closes every outline
    const auto at = [&](int x, int y) -> float {
        return x < 1 || y < 1 || x > letter.w || y > letter.h ? 0.0f : letter.alpha[size_t(y - 1) * letter.w + (x - 1)];
    };
    constexpr float kHalf = 127.5f;
    // Edges between neighboring centers: 2 * cell (to the right) and 2 * cell + 1 (downwards).
    const auto horizontal = [&](int x, int y) { return 2 * (y * w + x); };
    const auto vertical = [&](int x, int y) { return 2 * (y * w + x) + 1; };
    std::map<int, int> next;  // the edge an outline crosses after this one
    for (int y = 0; y + 1 < h; ++y)
        for (int x = 0; x + 1 < w; ++x) {
            const float tl = at(x, y), tr = at(x + 1, y), br = at(x + 1, y + 1), bl = at(x, y + 1);
            const int inside = int(tl > kHalf) | int(tr > kHalf) << 1 | int(br > kHalf) << 2 | int(bl > kHalf) << 3;
            const int t = horizontal(x, y), b = horizontal(x, y + 1), l = vertical(x, y), r = vertical(x + 1, y);
            const bool joined = (tl + tr + br + bl) / 4 > kHalf;  // two opposite corners: one shape or two
            switch (inside) {
            case 1: next[t] = l; break;
            case 2: next[r] = t; break;
            case 3: next[r] = l; break;
            case 4: next[b] = r; break;
            case 5:
                if (joined) next[t] = r, next[b] = l;
                else next[t] = l, next[b] = r;
                break;
            case 6: next[b] = t; break;
            case 7: next[b] = l; break;
            case 8: next[l] = b; break;
            case 9: next[t] = b; break;
            case 10:
                if (joined) next[r] = b, next[l] = t;
                else next[r] = t, next[l] = b;
                break;
            case 11: next[r] = b; break;
            case 12: next[l] = r; break;
            case 13: next[t] = r; break;
            case 14: next[l] = t; break;
            default: break;
            }
        }
    const auto place = [&](int edge) {
        const int x = (edge / 2) % w, y = (edge / 2) / w;
        const bool down = edge & 1;
        const float a = at(x, y), b = down ? at(x, y + 1) : at(x + 1, y);
        const float f = (kHalf - a) / (b - a);
        // Pixel 1 of the bordered picture is the letter's first: its center lies at 0.5.
        return down ? Point{float(x) - 0.5f, float(y) - 0.5f + f} : Point{float(x) - 0.5f + f, float(y) - 0.5f};
    };
    std::vector<Contour> result;
    while (!next.empty()) {
        Contour contour;
        for (auto it = next.begin(); it != next.end();) {
            contour.push_back(place(it->first));
            const int following = it->second;
            next.erase(it);
            it = next.find(following);
        }
        if (contour.size() >= 6) result.push_back(std::move(contour));  // not specks of one pixel
    }
    return result;
}

// Evens out the pixel steps, then keeps only the points that shape the outline.
Contour simplify(const Contour& source) {
    const size_t n = source.size();
    Contour smooth(n);
    for (size_t i = 0; i < n; ++i) {
        const Point &a = source[(i + n - 1) % n], &b = source[i], &c = source[(i + 1) % n];
        smooth[i] = {(a.x + 2 * b.x + c.x) / 4, (a.y + 2 * b.y + c.y) / 4};
    }
    // Two far points split the closed line; each half is thinned (Douglas-Peucker).
    size_t far = 0;
    float best = -1;
    for (size_t i = 0; i < n; ++i) {
        const float d = std::hypot(smooth[i].x - smooth[0].x, smooth[i].y - smooth[0].y);
        if (d > best) best = d, far = i;
    }
    std::vector<bool> keep(n);
    keep[0] = keep[far] = true;
    std::vector<std::pair<size_t, size_t>> open{{0, far}, {far, n}};
    while (!open.empty()) {
        const auto [from, to] = open.back();
        open.pop_back();
        const Point a = smooth[from], b = smooth[to % n];
        const float dx = b.x - a.x, dy = b.y - a.y, length = std::hypot(dx, dy);
        size_t worst = from;
        float distance = 0.06f;  // source pixels
        for (size_t i = from + 1; i < to; ++i) {
            const float px = smooth[i].x - a.x, py = smooth[i].y - a.y;
            const float d = length > 0 ? std::fabs(px * dy - py * dx) / length : std::hypot(px, py);
            if (d > distance) distance = d, worst = i;
        }
        if (worst == from) continue;
        keep[worst] = true;
        open.push_back({from, worst});
        open.push_back({worst, to});
    }
    Contour result;
    for (size_t i = 0; i < n; ++i)
        if (keep[i]) result.push_back(smooth[i]);
    return result;
}

// Font units: the em, and the height of a capital (more than usual: the small letters are very small).
constexpr int kUnits = 1000, kCapital = 820;

struct Glyph {
    int advance = 0, left = 0;
    std::array<int, 4> box{};  // x min, y min, x max, y max
    size_t points = 0, contours = 0;
    Bytes data;
};

Glyph outlineGlyph(const Letter& letter, float scale, int gap) {
    Glyph glyph;
    const int left = gap / 2;
    glyph.advance = int(std::lround(letter.w * scale)) + gap;
    std::vector<std::vector<std::array<int, 2>>> contours;
    for (const Contour& traced : outlines(letter)) {
        std::vector<std::array<int, 2>> points;
        for (const Point& p : simplify(traced)) {
            const std::array<int, 2> at{int(std::lround(p.x * scale)) + left, int(std::lround((letter.above - p.y) * scale))};
            if (points.empty() || points.back() != at) points.push_back(at);
        }
        while (points.size() > 1 && points.back() == points.front()) points.pop_back();
        if (points.size() >= 3) contours.push_back(std::move(points));
    }
    if (contours.empty()) return glyph;
    auto& box = glyph.box;
    box = {1 << 20, 1 << 20, -(1 << 20), -(1 << 20)};
    for (const auto& contour : contours)
        for (const auto& p : contour)
            for (size_t axis = 0; axis < 2; ++axis) {
                box[axis] = (std::min)(box[axis], p[axis]);
                box[axis + 2] = (std::max)(box[axis + 2], p[axis]);
            }
    glyph.left = box[0];
    glyph.contours = contours.size();
    Bytes& out = glyph.data;
    put16(out, int(contours.size()));
    for (const int edge : box) put16(out, edge);
    for (const auto& contour : contours) {
        glyph.points += contour.size();
        put16(out, int(glyph.points) - 1);
    }
    put16(out, 0);                                       // no instructions
    out.insert(out.end(), glyph.points, uint8_t(0x01));  // every point lies on the outline
    for (size_t axis = 0; axis < 2; ++axis) {
        int last = 0;
        for (const auto& contour : contours)
            for (const auto& p : contour) put16(out, p[axis] - last), last = p[axis];
    }
    while (out.size() % 4) out.push_back(0);
    return glyph;
}

}  // namespace

std::vector<uint8_t> png(int width, int height, int channels, const std::vector<uint8_t>& pixels) {
    Bytes raw;
    const size_t row = size_t(width) * size_t(channels);
    raw.reserve((row + 1) * size_t(height));
    for (int y = 0; y < height; ++y) {
        raw.push_back(0);  // no row filter
        const auto at = pixels.begin() + std::ptrdiff_t(row * size_t(y));
        raw.insert(raw.end(), at, at + std::ptrdiff_t(row));
    }
    // Stored, not packed: the file is read once from this PC's disk, and no library is needed.
    Bytes data{0x78, 0x01};
    for (size_t at = 0; at < raw.size();) {
        const size_t part = (std::min)(raw.size() - at, size_t(65535));
        data.push_back(at + part == raw.size());
        data.push_back(uint8_t(part)), data.push_back(uint8_t(part >> 8));
        data.push_back(uint8_t(~part)), data.push_back(uint8_t(~part >> 8));
        data.insert(data.end(), raw.begin() + std::ptrdiff_t(at), raw.begin() + std::ptrdiff_t(at + part));
        at += part;
    }
    uint32_t a = 1, b = 0;
    for (const uint8_t byte : raw) a = (a + byte) % 65521, b = (b + a) % 65521;
    put32(data, b << 16 | a);

    Bytes out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    Bytes header;
    put32(header, uint32_t(width));
    put32(header, uint32_t(height));
    header.insert(header.end(), {uint8_t(8), uint8_t(channels == 4 ? 6 : 2), uint8_t(0), uint8_t(0), uint8_t(0)});
    chunk(out, "IHDR", header);
    chunk(out, "IDAT", data);
    chunk(out, "IEND", {});
    return out;
}

void crop(int& width, int& height, std::vector<uint8_t>& rgba) {
    int x0 = width, y0 = height, x1 = 0, y1 = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            if (rgba[(size_t(y) * width + x) * 4 + 3] <= 8) continue;
            x0 = (std::min)(x0, x), y0 = (std::min)(y0, y);
            x1 = (std::max)(x1, x + 1), y1 = (std::max)(y1, y + 1);
        }
    if (x1 <= x0) return;
    Bytes part;
    for (int y = y0; y < y1; ++y) {
        const auto row = rgba.begin() + std::ptrdiff_t((size_t(y) * width + x0) * 4);
        part.insert(part.end(), row, row + std::ptrdiff_t(x1 - x0) * 4);
    }
    width = x1 - x0, height = y1 - y0;
    rgba = std::move(part);
}

std::vector<uint8_t> font(const std::map<int, Letter>& letters, float capHeight) {
    if (letters.empty() || capHeight <= 0) return {};
    const float scale = kCapital / capHeight;
    const int gap = kCapital / 10;

    // Glyph 0 (a character the font lacks) is empty; then the space and the letters.
    std::vector<Glyph> glyphs(2);
    glyphs[0].advance = kCapital / 2;
    glyphs[1].advance = int(kCapital * 0.38f) + gap;
    std::vector<std::pair<int, int>> characters{{' ', 1}};  // character, glyph; in order
    for (const auto& [character, letter] : letters) {
        if (character <= ' ' || character > 0x7E) continue;
        characters.push_back({character, int(glyphs.size())});
        glyphs.push_back(outlineGlyph(letter, scale, gap));
    }

    std::array<int, 4> box{};
    int widest = 0, total = 0;
    size_t points = 0, contours = 0;
    for (const Glyph& g : glyphs) {
        for (size_t i = 0; i < 2; ++i) box[i] = (std::min)(box[i], g.box[i]), box[i + 2] = (std::max)(box[i + 2], g.box[i + 2]);
        widest = (std::max)(widest, g.advance), total += g.advance;
        points = (std::max)(points, g.points), contours = (std::max)(contours, g.contours);
    }
    const int ascent = (std::max)(box[3], 850), descent = (std::min)(box[1], -200);

    std::map<std::string, Bytes> tables;
    Bytes& glyf = tables["glyf"];
    Bytes& loca = tables["loca"];
    Bytes& hmtx = tables["hmtx"];
    for (const Glyph& g : glyphs) {
        put32(loca, uint32_t(glyf.size()));
        glyf.insert(glyf.end(), g.data.begin(), g.data.end());
        put16(hmtx, g.advance), put16(hmtx, g.left);
    }
    put32(loca, uint32_t(glyf.size()));

    Bytes& head = tables["head"];
    put32(head, 0x00010000), put32(head, 0x00010000), put32(head, 0), put32(head, 0x5F0F3CF5);
    put16(head, 3), put16(head, kUnits);
    for (int i = 0; i < 4; ++i) put32(head, 0);  // dates: not given
    for (const int edge : box) put16(head, edge);
    put16(head, 0), put16(head, 8), put16(head, 2), put16(head, 1), put16(head, 0);

    Bytes& hhea = tables["hhea"];
    put32(hhea, 0x00010000), put16(hhea, ascent), put16(hhea, descent), put16(hhea, 0), put16(hhea, widest);
    put16(hhea, 0), put16(hhea, 0), put16(hhea, box[2]), put16(hhea, 1);
    for (int i = 0; i < 7; ++i) put16(hhea, 0);
    put16(hhea, int(glyphs.size()));

    Bytes& maxp = tables["maxp"];
    put32(maxp, 0x00010000), put16(maxp, int(glyphs.size())), put16(maxp, int(points)), put16(maxp, int(contours));
    put16(maxp, 0), put16(maxp, 0), put16(maxp, 2);
    for (int i = 0; i < 8; ++i) put16(maxp, 0);

    Bytes& os2 = tables["OS/2"];
    put16(os2, 4), put16(os2, total / int(glyphs.size())), put16(os2, 400), put16(os2, 5), put16(os2, 0);
    for (const int v : {650, 600, 0, 75, 650, 600, 0, 350, 50, 300}) put16(os2, v);
    put16(os2, 0);                                 // family class
    os2.insert(os2.end(), size_t(10), uint8_t(0));  // panose
    put32(os2, 1);                                 // Basic Latin
    for (int i = 0; i < 3; ++i) put32(os2, 0);
    for (const char c : {'N', 'O', 'N', 'E'}) os2.push_back(uint8_t(c));
    put16(os2, 0x40), put16(os2, characters.front().first), put16(os2, characters.back().first);
    put16(os2, ascent), put16(os2, descent), put16(os2, 0), put16(os2, ascent), put16(os2, -descent);
    put32(os2, 1), put32(os2, 0);                  // Latin 1
    put16(os2, kCapital * 7 / 10), put16(os2, kCapital), put16(os2, 0), put16(os2, ' '), put16(os2, 1);

    // Characters to glyphs: one segment for each character, and the closing one.
    Bytes& cmap = tables["cmap"];
    const int segments = int(characters.size()) + 1;
    int power = 1, shift = 0;
    while (power * 2 <= segments) power *= 2, ++shift;
    put16(cmap, 0), put16(cmap, 2);
    put16(cmap, 0), put16(cmap, 3), put32(cmap, 20);
    put16(cmap, 3), put16(cmap, 1), put32(cmap, 20);
    put16(cmap, 4), put16(cmap, 16 + segments * 8), put16(cmap, 0);
    put16(cmap, segments * 2), put16(cmap, power * 2), put16(cmap, shift), put16(cmap, (segments - power) * 2);
    for (const auto& c : characters) put16(cmap, c.first);
    put16(cmap, 0xFFFF), put16(cmap, 0);
    for (const auto& c : characters) put16(cmap, c.first);
    put16(cmap, 0xFFFF);
    for (const auto& c : characters) put16(cmap, c.second - c.first);
    put16(cmap, 1);
    for (int i = 0; i < segments; ++i) put16(cmap, 0);

    Bytes& name = tables["name"];
    const std::vector<std::pair<int, std::string>> names = {
        {1, "Tenchu Z Menu"}, {2, "Regular"}, {3, "Tenchu Z Menu, made from the player's disc"},
        {4, "Tenchu Z Menu"}, {5, "Version 1.0"}, {6, "TenchuZMenu"}};
    put16(name, 0), put16(name, int(names.size())), put16(name, 6 + 12 * int(names.size()));
    int offset = 0;
    for (const auto& [id, value] : names) {
        put16(name, 3), put16(name, 1), put16(name, 0x409), put16(name, id), put16(name, int(value.size()) * 2), put16(name, offset);
        offset += int(value.size()) * 2;
    }
    for (const auto& item : names)
        for (const char c : item.second) put16(name, c);

    Bytes& post = tables["post"];
    put32(post, 0x00030000), put32(post, 0), put16(post, -100), put16(post, 50);
    for (int i = 0; i < 5; ++i) put32(post, 0);

    const auto sum = [](const Bytes& data) {
        uint32_t value = 0;
        for (size_t i = 0; i < data.size(); ++i) value += uint32_t(data[i]) << (24 - 8 * (i % 4));
        return value;
    };
    Bytes out;
    const int count = int(tables.size());
    power = 1, shift = 0;
    while (power * 2 <= count) power *= 2, ++shift;
    put32(out, 0x00010000), put16(out, count), put16(out, power * 16), put16(out, shift), put16(out, (count - power) * 16);
    size_t at = 12 + 16 * size_t(count), headAt = 0;
    for (const auto& [tag, data] : tables) {  // a std::map: in the order of their tags
        for (const char c : tag) out.push_back(uint8_t(c));
        put32(out, sum(data)), put32(out, uint32_t(at)), put32(out, uint32_t(data.size()));
        if (tag == "head") headAt = at;
        at += (data.size() + 3) & ~size_t(3);
    }
    for (const auto& item : tables) {
        out.insert(out.end(), item.second.begin(), item.second.end());
        while (out.size() % 4) out.push_back(0);
    }
    const uint32_t adjust = 0xB1B0AFBAu - sum(out);
    for (size_t i = 0; i < 4; ++i) out[headAt + 8 + i] = uint8_t(adjust >> (24 - 8 * i));
    return out;
}

bool write(const native_text::Atlas::ReadFile& read, const std::filesystem::path& folder, std::string& problem) {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    Bytes file, pixels;
    int width = 0, height = 0;
    // Every language's folder has the title screen; the first one the disc holds is used.
    bool title = false;
    for (const char* language : {"ENGLISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH"}) {
        title = read(std::string("DATA/TEXTURE/") + language + "/title.xpr", file) &&
                native_text::xpr2Image(file, "ttl", width, height, pixels);
        if (title) break;
    }
    if (!title) {
        problem = "The title screen's logo could not be read from the disc.";
        return false;
    }
    crop(width, height, pixels);
    bool saved = save(folder / "logo.png", png(width, height, 4, pixels));

    if (!native_text::xpr2Image(file, "ttl_bg", width, height, pixels)) {
        problem = "The title screen's picture could not be read from the disc.";
        return false;
    }
    Bytes opaque;
    opaque.reserve(pixels.size() / 4 * 3);
    for (size_t i = 0; i < pixels.size(); i += 4) opaque.insert(opaque.end(), {pixels[i], pixels[i + 1], pixels[i + 2]});
    saved = save(folder / "background.png", png(width, height, 3, opaque)) && saved;

    native_text::Atlas letters;
    if (!letters.loadGameLetters(read)) {
        problem = "The letters of the game's menus could not be read from the disc.";
        return false;
    }
    saved = save(folder / "menu.ttf", font(letters.letters(), letters.capHeight())) && saved;
    if (!saved) problem = "The launcher's pictures could not be saved.";
    return saved;
}

}  // namespace tz::host::launcher_art
