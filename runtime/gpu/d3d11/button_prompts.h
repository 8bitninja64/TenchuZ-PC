#pragma once
// Button prompts for the controller in use: the game draws Xbox 360 buttons (the coloured A/B/X/Y
// circles, LB/RB/LT/RT, Start/Back) from its own textures, both in an icon sheet (menu hints such as
// "A OK  B Back") and baked into the pictures of its tutorial text. With PlayStation or Nintendo
// prompts, every DXT3/5 texture with a transparent background is searched for those icons, which
// are then redrawn in place before the upload.
//
// Finding them: solid blobs (connected opaque pixels) are compared with the game's own icon sheet,
// which is recognised by its row of A, B, Y and X circles and serves as the templates. Nothing of
// the game's art is stored here; the new symbols and letters are drawn from vector shapes.
// Host only (texture cache thread), shared by Windows, Linux and Android.
#include <cstdint>
#include <vector>

namespace tz::gpu::button_prompts {

enum class Style : int { Xbox = 0, PlayStation = 1, Nintendo = 2 };

// The prompts to draw now: [input] button_prompts, or with "auto" the last controller used.
Style style();
// Changes when the style changes, or when the icon sheet was first seen while another style is on:
// the texture cache then rebuilds every upload.
uint32_t generation();

// For a texture about to be uploaded: Xenos format 19 (DXT2/3) or 20 (DXT4/5), linear blocks of
// a blocksWide*4 x blocksHigh*4 image. True with `rgba` holding the redrawn image (RGBA8, rows of
// width*4 bytes) when it holds button icons and the style is not Xbox.
bool restyle(uint32_t format, uint32_t width, uint32_t height, const uint8_t* blocks, size_t size, uint64_t contentHash,
             std::vector<uint8_t>& rgba);

// Exposed for tests.
void decodeBlocks(uint32_t format, uint32_t width, uint32_t height, const uint8_t* blocks, std::vector<uint8_t>& rgba);

}  // namespace tz::gpu::button_prompts
