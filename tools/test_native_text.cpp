// Tests for host/native_text.cpp (Options > Recomp Settings words): the XPR2 bundle decodes back
// (untile, 8-in-16 swap, DXT5 alpha) to the atlas coverage, and words land where find() says.
#include "host/native_text.h"

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>

using namespace tz::host::native_text;

static int failures = 0;
#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition);       \
            ++failures;                                                     \
        }                                                                   \
    } while (0)

static uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | d[at + 3];
}

static void decodeAlpha(const uint8_t block[16], uint8_t out[16]) {
    const int a0 = block[0], a1 = block[1];
    int levels[8] = {a0, a1};
    for (int i = 1; i < 7; ++i) levels[1 + i] = a0 > a1 ? ((7 - i) * a0 + i * a1) / 7 : 0;
    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) bits |= uint64_t(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) out[i] = uint8_t(levels[(bits >> (3 * i)) & 7]);
}

int main() {
    // Tiling is a permutation of the blocks of a 256x256-block surface.
    std::set<uint32_t> seen;
    for (uint32_t y = 0; y < 256; ++y)
        for (uint32_t x = 0; x < 256; ++x) seen.insert(tiledOffset(x, y, 256, 4));
    CHECK(seen.size() == 256 * 256 && *seen.rbegin() == 256 * 256 - 1);

    // One block: white color, alpha within a palette step.
    uint8_t coverage[16], block[16], back[16];
    for (int i = 0; i < 16; ++i) coverage[i] = uint8_t(i * 17);
    encodeAlphaBlock(coverage, block);
    decodeAlpha(block, back);
    for (int i = 0; i < 16; ++i) CHECK(std::abs(int(back[i]) - int(coverage[i])) <= 19);
    CHECK(block[8] == 0xFF && block[9] == 0xFF && block[10] == 0xFF && block[11] == 0xFF);

    Atlas atlas;
    if (!atlas.loadFont()) {
        std::printf("no system font: atlas checks skipped\n");
        return failures ? 1 : 0;
    }
    CHECK(atlas.add(Style::Heading, "Recomp Settings", 250));
    CHECK(atlas.add(Style::Row, "Frame Rate Limit", 300));
    CHECK(atlas.add(Style::Help, "A long help line that is certainly much wider than the box allows it to be", 500));
    CHECK(atlas.addArrow('>', 22));
    const Glyphs* heading = atlas.find(Style::Heading, "Recomp Settings");
    const Glyphs* row = atlas.find(Style::Row, "Frame Rate Limit");
    const Glyphs* help = atlas.find(Style::Help, "A long help line that is certainly much wider than the box allows it to be");
    CHECK(heading && heading->h == 64 && heading->w <= 250);
    CHECK(row && row->h == 36 && row->w > 60);
    CHECK(help && help->w <= 500);
    CHECK(!atlas.find(Style::Row, "Recomp Settings"));  // per style
    CHECK(atlas.add(Style::Row, "Frame Rate Limit", 300));  // again: same place
    CHECK(atlas.find(Style::Row, "Frame Rate Limit")->x == row->x);
    {
        // Short words go into the gaps long lines leave, and no two words overlap.
        Atlas packed;
        packed.loadFont();
        std::vector<Glyphs> placed;
        for (int i = 0; i < 40; ++i) {
            const std::string line = "A long help line number " + std::to_string(100 + i) + " that is wider than the box allows";
            CHECK(packed.add(Style::Help, line, 500));
            placed.push_back(*packed.find(Style::Help, line));
        }
        int bottom = 0;
        for (const Glyphs& g : placed) bottom = std::max(bottom, g.y + g.h);
        for (int i = 0; i < 8; ++i) {
            const std::string word = std::to_string(i);
            CHECK(packed.add(Style::Help, word, 500));
            placed.push_back(*packed.find(Style::Help, word));
            CHECK(placed.back().y + placed.back().h <= bottom);
        }
        for (size_t a = 0; a < placed.size(); ++a)
            for (size_t b = a + 1; b < placed.size(); ++b)
                CHECK(placed[a].x + placed[a].w <= placed[b].x || placed[b].x + placed[b].w <= placed[a].x ||
                      placed[a].y + placed[a].h <= placed[b].y || placed[b].y + placed[b].h <= placed[a].y);
    }
    // The words have ink inside their cells.
    int ink = 0;
    for (int y = row->y; y < row->y + row->h; ++y)
        for (int x = row->x; x < row->x + row->w; ++x) ink += atlas.coverage()[size_t(y) * Atlas::kSize + x] > 128;
    CHECK(ink > 200);

    // The bundle: header fields as the game's option.xpr, data decodes to the coverage.
    const std::vector<uint8_t> file = atlas.xpr2("recomp_words");
    CHECK(file.size() == 12 + 0x800 + size_t(Atlas::kSize) * Atlas::kHeight);
    CHECK(std::memcmp(file.data(), "XPR2", 4) == 0 && be32(file, 4) == 0x800 && be32(file, 8) == uint32_t(Atlas::kSize) * Atlas::kHeight);
    CHECK(be32(file, 12) == 1 && std::memcmp(file.data() + 16, "TX2D", 4) == 0);
    const size_t h = 12 + be32(file, 20);
    CHECK(be32(file, h + 28) == (0x80000002u | uint32_t(Atlas::kSize / 32) << 22) && be32(file, h + 32) == 0x54 && be32(file, h + 36) == (uint32_t(Atlas::kHeight - 1) << 13 | uint32_t(Atlas::kSize - 1)));
    const uint8_t* data = file.data() + 12 + 0x800;
    int worst = 0;
    for (uint32_t by = 0; by < uint32_t(Atlas::kHeight / 4); ++by)
        for (uint32_t bx = 0; bx < uint32_t(Atlas::kSize / 4); ++bx) {
            uint8_t raw[16];
            std::memcpy(raw, data + size_t(tiledOffset(bx, by, Atlas::kSize / 4, 4)) * 16, 16);
            for (int i = 0; i < 16; i += 2) std::swap(raw[i], raw[i + 1]);
            decodeAlpha(raw, back);
            for (int y = 0; y < 4; ++y)
                for (int x = 0; x < 4; ++x) {
                    const int want = atlas.coverage()[size_t(by * 4 + y) * Atlas::kSize + bx * 4 + x];
                    worst = std::max(worst, std::abs(want - int(back[y * 4 + x])));
                }
        }
    CHECK(worst <= 19);
    std::printf("native text: font %s, worst alpha error %d, %s\n", atlas.fontPath().c_str(), worst,
                failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
