// Writes every 2D texture of the disc's DATA folder as DDS files under the names texture packs use
// (docs/MODDING.md): dump_all_textures <DATA folder> <output folder>. The decoding and the names must stay the
// same as in runtime/gpu/d3d11/texture_cache.cpp (copied from there). index.csv lists where each one is used.
#include "gpu/d3d11/texture_replace.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace tz {
bool traceEnabled(const char*) { return false; }
void logf(const char*, ...) {}
}  // namespace tz

namespace fs = std::filesystem;
namespace replace = tz::gpu::texture_replace;

namespace {
struct FormatInfo {
    DXGI_FORMAT dxgi = DXGI_FORMAT_UNKNOWN;
    uint32_t blockSize = 1;     // texels per block edge (4 for BC formats)
    uint32_t bytesPerBlock = 4;
    enum class Convert { Copy, R5G6B5, R5G5B5A1, R4G4B4A4 } convert = Convert::Copy;
};

bool formatInfo(uint32_t format, FormatInfo& info) {
    using C = FormatInfo::Convert;
    switch (format) {
    case 2: info = {DXGI_FORMAT_R8_UNORM, 1, 1}; return true;                       // 8
    case 3: info = {DXGI_FORMAT_R8G8B8A8_UNORM, 1, 2, C::R5G5B5A1}; return true;     // 1_5_5_5
    case 4: info = {DXGI_FORMAT_R8G8B8A8_UNORM, 1, 2, C::R5G6B5}; return true;       // 5_6_5
    case 6: case 14: info = {DXGI_FORMAT_R8G8B8A8_UNORM, 1, 4}; return true;        // 8_8_8_8
    case 7: info = {DXGI_FORMAT_R10G10B10A2_UNORM, 1, 4}; return true;              // 2_10_10_10
    case 10: info = {DXGI_FORMAT_R8G8_UNORM, 1, 2}; return true;                    // 8_8
    case 15: info = {DXGI_FORMAT_R8G8B8A8_UNORM, 1, 2, C::R4G4B4A4}; return true;    // 4_4_4_4
    case 18: info = {DXGI_FORMAT_BC1_UNORM, 4, 8}; return true;                     // DXT1
    case 19: info = {DXGI_FORMAT_BC2_UNORM, 4, 16}; return true;                    // DXT2_3
    case 20: info = {DXGI_FORMAT_BC3_UNORM, 4, 16}; return true;                    // DXT4_5
    case 24: info = {DXGI_FORMAT_R16_UNORM, 1, 2}; return true;                     // 16
    case 25: info = {DXGI_FORMAT_R16G16_UNORM, 1, 4}; return true;                  // 16_16
    case 26: info = {DXGI_FORMAT_R16G16B16A16_UNORM, 1, 8}; return true;            // 16_16_16_16
    case 30: info = {DXGI_FORMAT_R16_FLOAT, 1, 2}; return true;
    case 31: info = {DXGI_FORMAT_R16G16_FLOAT, 1, 4}; return true;
    case 32: info = {DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 8}; return true;
    case 36: info = {DXGI_FORMAT_R32_FLOAT, 1, 4}; return true;
    case 37: info = {DXGI_FORMAT_R32G32_FLOAT, 1, 8}; return true;
    case 38: info = {DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16}; return true;
    case 49: info = {DXGI_FORMAT_BC5_UNORM, 4, 16}; return true;                    // DXN
    case 59: info = {DXGI_FORMAT_BC4_UNORM, 4, 8}; return true;                     // DXT5A
    default: return false;
    }
}

uint32_t log2Bytes(uint32_t bytes) {
    uint32_t log = 0;
    while ((1u << log) < bytes) ++log;
    return log;
}

// Block offset of (x, y) in a 2D tiled surface whose width (in blocks) is
// padded to 32. Tiles are 32x32 blocks with a fixed interleave inside.
uint32_t tiledOffset(uint32_t x, uint32_t y, uint32_t widthInBlocks, uint32_t logBpp) {
    const uint32_t alignedWidth = (widthInBlocks + 31) & ~31u;
    const uint32_t macro = ((x >> 5) + (y >> 5) * (alignedWidth >> 5)) << (logBpp + 7);
    const uint32_t micro = ((x & 7) + ((y & 6) << 2)) << logBpp;
    const uint32_t offset = macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 8) << (3 + logBpp)) + ((y & 1) << 4);
    return (((offset & ~511u) << 3) + ((offset & 448) << 2) + (offset & 63) + ((y & 16) << 7) +
            (((((y & 8) >> 2) + (x >> 3)) & 3) << 6)) >> logBpp;
}

void swapEndian(uint8_t* data, size_t size, uint32_t endian) {
    for (size_t i = 0; i + 3 < size; i += 4) {
        uint32_t v;
        std::memcpy(&v, data + i, 4);
        switch (endian) {
        case 1: v = ((v << 8) & 0xFF00FF00) | ((v >> 8) & 0x00FF00FF); break;
        case 2: v = _byteswap_ulong(v); break;
        case 3: v = (v << 16) | (v >> 16); break;
        default: break;
        }
        std::memcpy(data + i, &v, 4);
    }
}

uint64_t hashBytes(const uint8_t* data, size_t size) {
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i + 8 <= size; i += 8) {
        uint64_t word;
        std::memcpy(&word, data + i, 8);
        hash = (hash ^ word) * 1099511628211ull;
    }
    return hash;
}

// Texture pack names: every byte counts (hashBytes skips a tail shorter than 8 bytes).
uint64_t contentHash(const uint8_t* data, size_t size) {
    uint64_t hash = hashBytes(data, size);
    for (size_t i = size & ~size_t(7); i < size; ++i) hash = (hash ^ data[i]) * 1099511628211ull;
    return (hash ^ size) * 1099511628211ull;
}


uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

std::string clean(std::string name) {
    for (char& c : name)
        if (!isalnum(uint8_t(c)) && c != '-' && c != '_') c = '-';
    return name;
}

struct Texture {
    std::string file, format, uses;
    uint32_t width = 0, height = 0, count = 0;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return std::puts("usage: dump_all_textures <DATA folder> <output folder>"), 2;
    const fs::path data = argv[1], out = argv[2];
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(data)) {
        std::string extension = entry.path().extension().string();
        for (char& c : extension) c = char(tolower(c));
        if (entry.is_regular_file() && (extension == ".xpr" || extension == ".bin")) files.push_back(entry.path());
    }
    // A texture used in several files goes into the first one's folder: English before other languages.
    auto rank = [](const fs::path& p) {
        const std::string text = p.generic_string();
        for (const char* language : {"/FRENCH/", "/GERMAN/", "/ITALIAN/", "/SPANISH/"})
            if (text.find(language) != std::string::npos) return 1;
        return 0;
    };
    std::sort(files.begin(), files.end(), [&](const fs::path& a, const fs::path& b) {
        return std::make_pair(rank(a), a) < std::make_pair(rank(b), b);
    });
    std::map<std::string, Texture> textures;
    std::map<std::string, uint32_t> skipped;
    size_t entries = 0;
    for (const auto& path : files) {
        std::ifstream stream(path, std::ios::binary);
        const std::vector<char> raw((std::istreambuf_iterator<char>(stream)), {});
        const auto* file = reinterpret_cast<const uint8_t*>(raw.data());
        const std::string source = fs::relative(path, data).generic_string();
        const char magic[] = {'X', 'P', 'R', '2'};
        for (auto at = std::search(raw.begin(), raw.end(), magic, magic + 4); at != raw.end();
             at = std::search(at + 4, raw.end(), magic, magic + 4)) {
            const size_t start = size_t(at - raw.begin()), base = start + 12;
            if (base + 4 > raw.size()) break;
            const uint32_t headerSize = be32(file + start + 4), dataSize = be32(file + start + 8), count = be32(file + base);
            const size_t pixels = base + headerSize;
            if (count > 5000 || pixels + dataSize > raw.size()) { ++skipped["not a package: " + source]; continue; }
            for (uint32_t i = 0; i < count; ++i) {
                const uint8_t* record = file + base + 4 + i * 16;
                const std::string name = reinterpret_cast<const char*>(file + base + be32(record + 12));
                ++entries;
                if (std::memcmp(record, "TX2D", 4) != 0) { ++skipped["cube map"]; continue; }
                uint32_t words[6];
                for (int w = 0; w < 6; ++w) words[w] = be32(file + base + be32(record + 4) + 28 + w * 4);
                const uint32_t format = words[1] & 63, endian = (words[1] >> 6) & 3, address = words[1] & 0xFFFFF000u;
                const uint32_t width = (words[2] & 0x1FFF) + 1, height = ((words[2] >> 13) & 0x1FFF) + 1;
                const bool tiled = words[0] >> 31;
                FormatInfo info;
                if (!formatInfo(format, info)) { ++skipped["format " + std::to_string(format)]; continue; }
                const uint32_t blocksWide = (width + info.blockSize - 1) / info.blockSize;
                const uint32_t blocksHigh = (height + info.blockSize - 1) / info.blockSize;
                const uint32_t pitchBlocks = (std::max)(((words[0] >> 22) & 0x1FF) * 32 / info.blockSize, blocksWide);
                const uint32_t paddedWide = (pitchBlocks + 31) & ~31u, paddedHigh = (blocksHigh + 31) & ~31u;
                const size_t size = tiled ? size_t(paddedWide) * paddedHigh * info.bytesPerBlock
                                          : size_t(pitchBlocks) * blocksHigh * info.bytesPerBlock;
                if (size_t(address) >= dataSize) { ++skipped["outside the package"]; continue; }
                std::vector<uint8_t> bytes(size);
                std::memcpy(bytes.data(), file + pixels + address, (std::min)(size, size_t(dataSize) - address));
                swapEndian(bytes.data(), bytes.size(), endian);
                std::vector<uint8_t> blocks(size_t(blocksWide) * blocksHigh * info.bytesPerBlock);
                const uint32_t logBpp = log2Bytes(info.bytesPerBlock);
                for (uint32_t y = 0; y < blocksHigh; ++y)
                    for (uint32_t x = 0; x < blocksWide; ++x) {
                        const size_t from = (tiled ? size_t(tiledOffset(x, y, pitchBlocks, logBpp)) : size_t(y) * pitchBlocks + x) *
                                            info.bytesPerBlock;
                        if (from + info.bytesPerBlock <= size)
                            std::memcpy(&blocks[(size_t(y) * blocksWide + x) * info.bytesPerBlock], &bytes[from], info.bytesPerBlock);
                    }
                const replace::Key key{width, height, format, contentHash(blocks.data(), blocks.size())};
                Texture& texture = textures[key.name()];
                ++texture.count;
                if (texture.count <= 12) texture.uses += (texture.uses.empty() ? "" : " | ") + source + ":" + name;
                if (texture.count > 1) continue;
                std::vector<uint8_t> converted;
                const uint8_t* upload = blocks.data();
                uint32_t rowPitch = blocksWide * info.bytesPerBlock;
                DXGI_FORMAT dxgi = info.dxgi;
                if (info.convert != FormatInfo::Convert::Copy) {
                    converted.resize(size_t(width) * height * 4);
                    for (size_t i = 0; i < size_t(width) * height; ++i) {
            uint16_t v;
                        std::memcpy(&v, &blocks[i * 2], 2);
                        uint8_t* out = &converted[i * 4];
                        switch (info.convert) {
                        case FormatInfo::Convert::R5G6B5:
                            out[0] = uint8_t((v & 31) * 255 / 31);
                            out[1] = uint8_t(((v >> 5) & 63) * 255 / 63);
                            out[2] = uint8_t((v >> 11) * 255 / 31);
                            out[3] = 255;
                            break;
                        case FormatInfo::Convert::R5G5B5A1:
                            out[0] = uint8_t((v & 31) * 255 / 31);
                            out[1] = uint8_t(((v >> 5) & 31) * 255 / 31);
                            out[2] = uint8_t(((v >> 10) & 31) * 255 / 31);
                            out[3] = (v >> 15) ? 255 : 0;
                            break;
                        default:  // 4_4_4_4
                            out[0] = uint8_t((v & 15) * 17);
                            out[1] = uint8_t(((v >> 4) & 15) * 17);
                            out[2] = uint8_t(((v >> 8) & 15) * 17);
                            out[3] = uint8_t((v >> 12) * 17);
                            break;
                        }
                    }
                    upload = converted.data();
                    rowPitch = width * 4;
                }
                // Stage files share a folder name with their number: MODEL/STG/02/ST02.bin -> MODEL/STG/02.
                fs::path folder = fs::path(source).parent_path();
                const fs::path relative = folder / (key.name() + "_" + clean(name) + ".dds");
                fs::create_directories(out / folder);
                const std::string dds = replace::writeDds(dxgi, blocksWide * info.blockSize, blocksHigh * info.blockSize, upload, rowPitch);
                std::ofstream(out / relative, std::ios::binary).write(dds.data(), std::streamsize(dds.size()));
                texture.file = relative.generic_string();
                texture.format = "f" + std::to_string(format);
                texture.width = width, texture.height = height;
            }
        }
    }
    std::ofstream index(out / "index.csv", std::ios::binary);
    index << "file,width,height,format,times used,used in (first 12)\n";
    for (const auto& [name, t] : textures)
        index << t.file << ',' << t.width << ',' << t.height << ',' << t.format << ',' << t.count << ",\"" << t.uses << "\"\n";
    std::printf("%zu textures in %zu files, %zu different ones written\n", entries, files.size(), textures.size());
    for (const auto& [why, count] : skipped) std::printf("  left out: %u %s\n", count, why.c_str());
    return 0;
}
