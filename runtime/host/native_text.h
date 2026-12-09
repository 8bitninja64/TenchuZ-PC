#pragma once
// Text for the game's own menus (Options > Recomp Settings): the game draws every menu word
// from texture atlases, so new words are rasterized here into one atlas in the format of the
// game's own menu textures (DXT5, Xenos-tiled, 8-in-16 endian) and wrapped in an XPR2 bundle,
// which the game registers and draws like its own (kernel/native_options.cpp).
// Host-only code (no guest memory), shared by Windows, Linux and Android.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace tz::host::native_text {

// Text sizes matching the game's menu words in 1280x720 units.
enum class Style {
    Heading,  // left list entry (the game's "Control Settings"): 64 units tall
    Row,      // right panel labels and values ("Auto-Target", "On"): 36 units tall
    Help,     // one line of the help box at the bottom: 30 units tall
};

struct Glyphs {
    int x = 0, y = 0, w = 0, h = 0;  // atlas pixels (1 pixel = 1 unit when drawn)
};

class Atlas {
public:
    static constexpr int kSize = 2048;

    // Loads a system font (Windows: a handwritten one close to the game's lettering).
    bool loadFont();
    const std::string& fontPath() const { return fontPath_; }
    // Rasterizes text once per style (white, coverage in alpha); later calls return the same
    // place. Text wider than maxWidth is narrowed to fit. False when the atlas is full.
    bool add(Style style, const std::string& text, int maxWidth);
    // Solid triangles pointing up, down, left or right ('^', 'v', '<', '>'), size x size.
    bool addArrow(char direction, int size);
    const Glyphs* find(Style style, const std::string& text) const;
    const Glyphs* arrow(char direction) const;
    // The atlas as a complete XPR2 file holding one kSize x kSize DXT5 texture.
    std::vector<uint8_t> xpr2(const std::string& textureName) const;
    // Plain 8-bit coverage (tests and debugging dumps).
    const std::vector<uint8_t>& coverage() const { return alpha_; }

private:
    bool place(int w, int h, Glyphs& out);
    std::vector<uint8_t> font_;
    std::string fontPath_;
    std::vector<uint8_t> alpha_ = std::vector<uint8_t>(size_t(kSize) * kSize);
    std::map<std::string, Glyphs> entries_;
    int shelfX_ = 0, shelfY_ = 0, shelfH_ = 0;
};

// Exposed for tests: the Xenos 2D tiled block offset (same as gpu/d3d11/texture_cache.cpp).
uint32_t tiledOffset(uint32_t x, uint32_t y, uint32_t widthInBlocks, uint32_t logBpp);
// One DXT5 block (16 bytes, little endian) of white with the given 4x4 coverage.
void encodeAlphaBlock(const uint8_t coverage[16], uint8_t out[16]);

}  // namespace tz::host::native_text
