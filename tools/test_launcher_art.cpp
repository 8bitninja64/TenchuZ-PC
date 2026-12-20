// Tests for host/launcher_art.cpp with made-up pictures: the PNG file's parts, cropping, and a
// font from letter pictures, drawn again with stb_truetype (part of Dear ImGui).
#include "host/launcher_art.h"

#include <cstdio>
#include <cstring>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#define STBRP_STATIC
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "imstb_truetype.h"

using namespace tz::host;
using Letter = native_text::Atlas::Letter;

static int failures = 0;
#define CHECK(condition)                                              \
    do {                                                              \
        if (!(condition)) {                                           \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition); \
            ++failures;                                               \
        }                                                             \
    } while (0)

static uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return uint32_t(d[at]) << 24 | uint32_t(d[at + 1]) << 16 | uint32_t(d[at + 2]) << 8 | d[at + 3];
}

int main() {
    // Three rows of two pixels; IHDR, IDAT (zlib, stored) and IEND in order.
    const std::vector<uint8_t> pixels = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
    const auto picture = launcher_art::png(2, 3, 3, pixels);
    CHECK(picture.size() > 60 && std::memcmp(picture.data(), "\x89PNG\r\n\x1a\n", 8) == 0);
    CHECK(be32(picture, 8) == 13 && std::memcmp(&picture[12], "IHDR", 4) == 0 && be32(picture, 16) == 2 && be32(picture, 20) == 3);
    CHECK(picture[24] == 8 && picture[25] == 2);
    const uint8_t end[] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};  // the known checksum
    CHECK(std::memcmp(&picture[picture.size() - 12], end, 12) == 0);
    const size_t data = 33 + 8;  // after the IDAT name
    CHECK(std::memcmp(&picture[37], "IDAT", 4) == 0 && picture[data] == 0x78 && picture[data + 2] == 1);
    CHECK(picture[data + 3] == 21 && picture[data + 5] == uint8_t(~21) && picture[data + 7] == 0 && picture[data + 8] == 1);

    int width = 4, height = 3;
    std::vector<uint8_t> rgba(size_t(width) * height * 4, 0);
    rgba[(1 * 4 + 2) * 4 + 3] = 255;
    rgba[(1 * 4 + 2) * 4] = 77;
    launcher_art::crop(width, height, rgba);
    CHECK(width == 1 && height == 1 && rgba.size() == 4 && rgba[0] == 77);

    // A square ring 20 high standing on the line: ink around a hole.
    Letter ring;
    ring.w = ring.h = ring.above = 20;
    ring.alpha.assign(400, 0);
    for (int y = 0; y < 20; ++y)
        for (int x = 0; x < 20; ++x)
            if (x < 5 || x >= 15 || y < 5 || y >= 15) ring.alpha[size_t(y) * 20 + x] = 255;
    Letter bar;  // below the line by 4
    bar.w = 6, bar.h = 24, bar.above = 20;
    bar.alpha.assign(6 * 24, 255);
    const auto file = launcher_art::font({{'O', ring}, {'p', bar}}, 20);
    CHECK(file.size() > 400 && be32(file, 0) == 0x00010000);
    uint32_t sum = 0;
    for (size_t i = 0; i + 4 <= file.size(); i += 4) sum += be32(file, i);
    CHECK(file.size() % 4 == 0 && sum == 0xB1B0AFBAu);

    stbtt_fontinfo font;
    CHECK(stbtt_InitFont(&font, file.data(), 0) != 0);
    CHECK(stbtt_FindGlyphIndex(&font, ' ') == 1 && stbtt_FindGlyphIndex(&font, 'O') == 2 && stbtt_FindGlyphIndex(&font, 'p') == 3);
    CHECK(stbtt_FindGlyphIndex(&font, 'X') == 0 && stbtt_FindGlyphIndex(&font, 0xE9) == 0);
    int advance = 0, left = 0, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetCodepointHMetrics(&font, 'O', &advance, &left);
    stbtt_GetCodepointBox(&font, 'O', &x0, &y0, &x1, &y1);
    CHECK(advance == 902 && left == x0 && y0 >= -5 && y0 <= 5 && y1 >= 815 && y1 <= 825);
    stbtt_GetCodepointBox(&font, 'p', &x0, &y0, &x1, &y1);
    CHECK(y0 >= -169 && y0 <= -159);
    // Drawn 82 pixels high: ink at the edge, none in the hole.
    unsigned char bitmap[100 * 100] = {};
    stbtt_MakeCodepointBitmap(&font, bitmap, 90, 90, 100, 0.1f, 0.1f, 'O');
    CHECK(bitmap[35 * 100 + 8] == 255 && bitmap[35 * 100 + 35] == 0 && bitmap[8 * 100 + 35] == 255);

    CHECK(launcher_art::font({}, 20).empty() && launcher_art::font({{'O', ring}}, 0).empty());
    std::string problem;
    CHECK(!launcher_art::write([](const std::string&, std::vector<uint8_t>&) { return false; }, std::filesystem::temp_directory_path() / "tenchu_launcher_art_test", problem));
    CHECK(!problem.empty());
    std::error_code error;
    std::filesystem::remove(std::filesystem::temp_directory_path() / "tenchu_launcher_art_test", error);
    if (!failures) std::printf("launcher art tests passed\n");
    return failures ? 1 : 0;
}
