#pragma once
// Text for the game's own menus (Options > Recomp Settings): the game draws every menu word
// from texture atlases, so new words are rasterized here into one atlas in the format of the
// game's own menu textures (DXT5, Xenos-tiled, 8-in-16 endian) and wrapped in an XPR2 bundle,
// which the game registers and draws like its own (kernel/native_options.cpp).
// Host-only code (no guest memory), shared by Windows, Linux and Android.
#include <cstdint>
#include <functional>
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
    static constexpr int kSize = 2048;     // width
    static constexpr int kHeight = 3072;  // room for every word of the menu ("[options] no room for" in the log)

    // Loads a system font (Windows: a handwritten one close to the game's lettering).
    bool loadFont();
    const std::string& fontPath() const { return fontPath_; }
    // The game's own letters: its name-entry alphabet (DATA/TEXTURE/<language>/pausemenu_lobby.xpr,
    // texture "save3": A-Z a-z 0-9 % ( ) : , -; '.' from chrmake.xpr "chm_04"), the lettering of
    // the Options menu's own words. read(path, bytes) reads a disc file. Characters the alphabet
    // lacks come from the system font (loadFont), scaled to the same capitals.
    using ReadFile = std::function<bool(const std::string&, std::vector<uint8_t>&)>;
    bool loadGameLetters(const ReadFile& read);
    bool gameLetters() const { return !letters_.empty(); }
    // Rasterizes text once per style (white, coverage in alpha); later calls return the same
    // place. Text wider than maxWidth is narrowed to fit. False when the atlas is full.
    bool add(Style style, const std::string& text, int maxWidth);
    // Solid triangles pointing up, down, left or right ('^', 'v', '<', '>'), size x size.
    bool addArrow(char direction, int size);
    const Glyphs* find(Style style, const std::string& text) const;
    const Glyphs* arrow(char direction) const;
    // The atlas as a complete XPR2 file holding one kSize x kHeight DXT5 texture.
    std::vector<uint8_t> xpr2(const std::string& textureName) const;
    // Plain 8-bit coverage (tests and debugging dumps).
    const std::vector<uint8_t>& coverage() const { return alpha_; }

    // One letter: coverage, size, and how far its top lies above the baseline (source pixels).
    struct Letter {
        std::vector<uint8_t> alpha;
        int w = 0, h = 0, above = 0;
    };

    // The game's alphabet by character, and the height of its capitals (source pixels).
    const std::map<int, Letter>& letters() const { return letters_; }
    float capHeight() const { return capHeight_; }

private:
    bool place(int w, int h, Glyphs& out);
    bool addGameLetters(Style style, const std::string& text, int maxWidth);
    const Letter* letter(int codepoint);
    std::map<int, Letter> letters_;          // the game's alphabet
    std::map<int, Letter> fallbackLetters_;  // from the system font, made on first use
    float capHeight_ = 0;  // source pixels of a capital ('H')
    std::vector<uint8_t> font_;
    std::string fontPath_;
    std::vector<uint8_t> alpha_ = std::vector<uint8_t>(size_t(kSize) * kHeight);
    std::map<std::string, Glyphs> entries_;
    struct Shelf {
        int x = 0, y = 0, h = 0;  // where the next word goes, and the row's height
    };
    std::vector<Shelf> shelves_;
};

// Exposed for tests: the Xenos 2D tiled block offset (same as gpu/d3d11/texture_cache.cpp).
uint32_t tiledOffset(uint32_t x, uint32_t y, uint32_t widthInBlocks, uint32_t logBpp);
// The alpha of a DXT4/5 texture named `name` in an XPR2 bundle (Xenos tiled or linear, 8-in-16).
bool xpr2Alpha(const std::vector<uint8_t>& file, const std::string& name, int& width, int& height,
               std::vector<uint8_t>& alpha);
// The same texture with its colors: 4 bytes a pixel (red, green, blue, alpha).
bool xpr2Image(const std::vector<uint8_t>& file, const std::string& name, int& width, int& height,
               std::vector<uint8_t>& rgba);
// One DXT5 block (16 bytes, little endian) of white with the given 4x4 coverage.
void encodeAlphaBlock(const uint8_t coverage[16], uint8_t out[16]);

}  // namespace tz::host::native_text
