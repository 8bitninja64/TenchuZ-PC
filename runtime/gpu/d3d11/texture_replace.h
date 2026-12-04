#pragma once
// Texture packs and texture dumping (mods/textures, mods/dump/textures next to TenchuZ.ini).
//
// Every guest texture the game uploads is decoded to a linear host-format image (untiled,
// byte-swapped). Its name is a hash of that image plus its size and Xenos format:
//   tex_<width>x<height>_f<format>_<hash>.dds
// Dumping writes each new one once; a pack holds files with the same names (any subfolder,
// optional suffix after the name: "tex_256x256_f18_0123456789abcdef_sharper.dds"). A
// replacement may be larger than the original, in any DDS format D3D11 can sample (BC1-BC7,
// RGBA8...), with or without mips.
#include <d3d11.h>
#include <cstdint>
#include <string>

namespace tz::gpu::texture_replace {

struct Key {
    uint32_t width = 0, height = 0, format = 0;
    uint64_t hash = 0;
    std::string name() const;  // tex_WxH_fF_HASH
};

// Whether uploads need a key at all (packs on with files present, or dumping on).
bool active();
// Bumped when packs are reloaded or switched: the texture cache then rebuilds its uploads.
uint32_t generation();
// Rescans mods/textures (the menu's "Reload texture packs"; settings changes).
void reload();

// A replacement for the key, created on the device, or nullptr. *hasMips: the file had mips.
ID3D11ShaderResourceView* load(ID3D11Device* device, const Key& key, bool* hasMips);
// Writes the decoded image as mods/dump/textures/<name>.dds, once per key.
void dump(const Key& key, DXGI_FORMAT format, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch);

// DDS helpers (also used by tools/test_texture_replace.cpp).
struct DdsImage {
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0, height = 0, mips = 1;
    std::string data;  // all mips, tightly packed
};
bool parseDds(const std::string& file, DdsImage& out, std::string* error = nullptr);
std::string writeDds(DXGI_FORMAT format, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch);
// Bytes of one row of blocks (or pixels) and the number of such rows, 0 when unsupported.
bool surfaceSize(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t& rowBytes, uint32_t& rows);

}  // namespace tz::gpu::texture_replace
