#include "texture_replace.h"

#include "host/settings.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <vector>

// Logging from kernel.h, declared here so the unit test needs no guest headers.
namespace tz {
bool traceEnabled(const char* category);
void logf(const char* format, ...);
}  // namespace tz
#define TZ_TRACE(category, ...)     do { static const bool tzTraceOn = ::tz::traceEnabled(category); if (tzTraceOn) ::tz::logf(__VA_ARGS__); } while (0)

namespace tz::gpu::texture_replace {
namespace {

std::string utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

constexpr uint32_t fourCC(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 |
           uint32_t(uint8_t(s[3])) << 24;
}

// DDS_HEADER (124 bytes after the magic) and DDS_HEADER_DXT10.
struct PixelFormat {
    uint32_t size, flags, fourCC, rgbBits, r, g, b, a;
};
struct Header {
    uint32_t size, flags, height, width, pitch, depth, mips, reserved1[11];
    PixelFormat pf;
    uint32_t caps, caps2, caps3, caps4, reserved2;
};
struct Header10 {
    uint32_t format, dimension, misc, arraySize, misc2;
};
static_assert(sizeof(Header) == 124 && sizeof(Header10) == 20);

constexpr uint32_t kFourCC = 0x4, kRgb = 0x40, kAlphaPixels = 0x1, kLuminance = 0x20000;
constexpr uint32_t kCaps = 0x1, kHeight = 0x2, kWidth = 0x4, kPixelFormat = 0x1000, kMipCount = 0x20000,
                   kLinearSize = 0x80000, kPitch = 0x8;

std::mutex g_mutex;
bool g_scanned = false;
std::map<std::string, std::filesystem::path> g_files;  // key name -> replacement file
std::set<std::string> g_failed;                         // logged once
std::set<std::string> g_dumped;
std::atomic<uint32_t> g_generation{1};
uint64_t g_dumpCount = 0;

std::filesystem::path packDirectory() { return host::modsDirectory() / "textures"; }
std::filesystem::path dumpDirectory() { return host::modsDirectory() / "dump" / "textures"; }

// "tex_256x256_f18_0123456789abcdef[_anything]" -> the first four parts, lower case.
bool keyNameOf(std::string stem, std::string& name) {
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    std::vector<std::string> parts;
    for (size_t start = 0; parts.size() < 4;) {
        const size_t end = stem.find('_', start);
        parts.push_back(stem.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (parts.size() < 4 || parts[0] != "tex" || parts[1].find('x') == std::string::npos || parts[2].size() < 2 ||
        parts[2][0] != 'f' || parts[3].size() != 16 ||
        parts[3].find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    name = parts[0] + "_" + parts[1] + "_" + parts[2] + "_" + parts[3];
    return true;
}

void scanLocked() {
    g_files.clear();
    g_failed.clear();
    g_scanned = true;
    std::error_code error;
    const auto root = packDirectory();
    if (!std::filesystem::is_directory(root, error)) return;
    size_t duplicates = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(
             root, std::filesystem::directory_options::skip_permission_denied, error);
         !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
        if (!it->is_regular_file(error)) continue;
        auto extension = it->path().extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        std::string name;
        if (extension != ".dds" || !keyNameOf(it->path().stem().string(), name)) continue;
        // Sorted iteration is not guaranteed: the alphabetically first path wins, for repeatable results.
        auto [entry, inserted] = g_files.emplace(name, it->path());
        if (!inserted) {
            ++duplicates;
            if (it->path() < entry->second) entry->second = it->path();
        }
    }
    logf("[textures] %zu replacement textures in %s%s", g_files.size(), utf8(root).c_str(),
         duplicates ? (" (" + std::to_string(duplicates) + " duplicates ignored)").c_str() : "");
}

bool readFile(const std::filesystem::path& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::ostringstream text;
    text << file.rdbuf();
    out = std::move(text).str();
    return true;
}

}  // namespace

std::string Key::name() const {
    char text[64];
    std::snprintf(text, sizeof(text), "tex_%ux%u_f%u_%016llx", width, height, format, (unsigned long long)hash);
    return text;
}

bool surfaceSize(DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t& rowBytes, uint32_t& rows) {
    uint32_t block = 0, bytes = 0;
    switch (format) {
    case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: case DXGI_FORMAT_BC4_UNORM: case DXGI_FORMAT_BC4_SNORM:
        block = 4, bytes = 8; break;
    case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB: case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB: case DXGI_FORMAT_BC5_UNORM: case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_UF16: case DXGI_FORMAT_BC6H_SF16: case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        block = 4, bytes = 16; break;
    case DXGI_FORMAT_R8_UNORM: block = 1, bytes = 1; break;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_FLOAT: block = 1, bytes = 2; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16_UNORM: case DXGI_FORMAT_R16G16_FLOAT: case DXGI_FORMAT_R32_FLOAT:
        block = 1, bytes = 4; break;
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R32G32_FLOAT:
        block = 1, bytes = 8; break;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: block = 1, bytes = 16; break;
    default: return false;
    }
    rowBytes = (std::max)(1u, (width + block - 1) / block) * bytes;
    rows = (std::max)(1u, (height + block - 1) / block);
    return true;
}

bool parseDds(const std::string& file, DdsImage& out, std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    if (file.size() < 4 + sizeof(Header) || std::memcmp(file.data(), "DDS ", 4) != 0) return fail("not a DDS file");
    Header header;
    std::memcpy(&header, file.data() + 4, sizeof(header));
    size_t offset = 4 + sizeof(Header);
    if (header.size != 124 || !header.width || !header.height) return fail("bad DDS header");
    if (header.depth > 1 || (header.caps2 & 0x200)) return fail("volume and cube DDS files are not supported");
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    const PixelFormat& pf = header.pf;
    if (pf.flags & kFourCC) {
        switch (pf.fourCC) {
        case fourCC("DXT1"): format = DXGI_FORMAT_BC1_UNORM; break;
        case fourCC("DXT2"): case fourCC("DXT3"): format = DXGI_FORMAT_BC2_UNORM; break;
        case fourCC("DXT4"): case fourCC("DXT5"): format = DXGI_FORMAT_BC3_UNORM; break;
        case fourCC("ATI1"): case fourCC("BC4U"): format = DXGI_FORMAT_BC4_UNORM; break;
        case fourCC("ATI2"): case fourCC("BC5U"): format = DXGI_FORMAT_BC5_UNORM; break;
        case fourCC("DX10"): {
            if (file.size() < offset + sizeof(Header10)) return fail("truncated DX10 header");
            Header10 h10;
            std::memcpy(&h10, file.data() + offset, sizeof(h10));
            offset += sizeof(Header10);
            if (h10.dimension != 3 /* TEXTURE2D */ || h10.arraySize > 1 || (h10.misc & 0x4 /* cube */))
                return fail("only single 2D textures are supported");
            format = DXGI_FORMAT(h10.format);
            break;
        }
        default: return fail("unsupported DDS compression (use DXT1/DXT5/BC4/BC5/BC7 or RGBA8)");
        }
    } else if ((pf.flags & kRgb) && pf.rgbBits == 32) {
        if (pf.r == 0xFF && pf.g == 0xFF00 && pf.b == 0xFF0000) format = DXGI_FORMAT_R8G8B8A8_UNORM;
        else if (pf.r == 0xFF0000 && pf.g == 0xFF00 && pf.b == 0xFF)
            format = (pf.flags & kAlphaPixels) && pf.a ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8X8_UNORM;
    } else if ((pf.flags & kLuminance) && pf.rgbBits == 8) {
        format = DXGI_FORMAT_R8_UNORM;
    }
    uint32_t rowBytes = 0, rows = 0;
    if (format == DXGI_FORMAT_UNKNOWN || !surfaceSize(format, 1, 1, rowBytes, rows))
        return fail("unsupported DDS pixel format");
    const uint32_t mips = (header.flags & kMipCount) && header.mips ? (std::min)(header.mips, 16u) : 1;
    size_t total = 0;
    for (uint32_t level = 0; level < mips; ++level) {
        surfaceSize(format, (std::max)(1u, header.width >> level), (std::max)(1u, header.height >> level), rowBytes, rows);
        total += size_t(rowBytes) * rows;
    }
    if (file.size() < offset + total) return fail("DDS file is shorter than its header says");
    out.format = format;
    out.width = header.width;
    out.height = header.height;
    out.mips = mips;
    out.data.assign(file.data() + offset, total);
    return true;
}

std::string writeDds(DXGI_FORMAT format, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) {
    uint32_t rowBytes = 0, rows = 0;
    if (!surfaceSize(format, width, height, rowBytes, rows)) return {};
    Header header{};
    header.size = 124;
    header.flags = kCaps | kHeight | kWidth | kPixelFormat;
    header.width = width;
    header.height = height;
    header.mips = 1;
    header.caps = 0x1000;  // DDSCAPS_TEXTURE
    header.pf.size = 32;
    uint32_t blockRow = 0, blockRows = 0;
    surfaceSize(format, 4, 4, blockRow, blockRows);
    const bool compressed = blockRows == 1;  // 4x4 texels in one row of blocks
    header.flags |= compressed ? kLinearSize : kPitch;
    header.pitch = compressed ? rowBytes * rows : rowBytes;
    bool dx10 = false;
    // Legacy headers where one exists: older image editors read those, not DX10.
    switch (format) {
    case DXGI_FORMAT_BC1_UNORM: header.pf.flags = kFourCC, header.pf.fourCC = fourCC("DXT1"); break;
    case DXGI_FORMAT_BC2_UNORM: header.pf.flags = kFourCC, header.pf.fourCC = fourCC("DXT3"); break;
    case DXGI_FORMAT_BC3_UNORM: header.pf.flags = kFourCC, header.pf.fourCC = fourCC("DXT5"); break;
    case DXGI_FORMAT_BC4_UNORM: header.pf.flags = kFourCC, header.pf.fourCC = fourCC("ATI1"); break;
    case DXGI_FORMAT_BC5_UNORM: header.pf.flags = kFourCC, header.pf.fourCC = fourCC("ATI2"); break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        header.pf = {32, kRgb | kAlphaPixels, 0, 32, 0xFF, 0xFF00, 0xFF0000, 0xFF000000u};
        break;
    case DXGI_FORMAT_R8_UNORM: header.pf = {32, kLuminance, 0, 8, 0xFF, 0, 0, 0}; break;
    default:
        header.pf.flags = kFourCC;
        header.pf.fourCC = fourCC("DX10");
        dx10 = true;
        break;
    }
    std::string out("DDS ", 4);
    out.append(reinterpret_cast<const char*>(&header), sizeof(header));
    if (dx10) {
        const Header10 h10{uint32_t(format), 3, 0, 1, 0};
        out.append(reinterpret_cast<const char*>(&h10), sizeof(h10));
    }
    for (uint32_t row = 0; row < rows; ++row)
        out.append(static_cast<const char*>(data) + size_t(row) * rowPitch, rowBytes);
    return out;
}

bool active() {
    const auto& s = host::settings();
    if (s.dumpTextures) return true;
    if (!s.texturePacks) return false;
    std::lock_guard lock(g_mutex);
    if (!g_scanned) scanLocked();
    return !g_files.empty();
}

uint32_t generation() { return g_generation; }

void reload() {
    {
        std::lock_guard lock(g_mutex);
        g_scanned = false;
        if (host::settings().texturePacks) scanLocked();
    }
    ++g_generation;
}

ID3D11ShaderResourceView* load(ID3D11Device* device, const Key& key, bool* hasMips) {
    if (!host::settings().texturePacks) return nullptr;
    const std::string name = key.name();
    std::filesystem::path path;
    {
        std::lock_guard lock(g_mutex);
        if (!g_scanned) scanLocked();
        auto it = g_files.find(name);
        if (it == g_files.end() || g_failed.count(name)) return nullptr;
        path = it->second;
    }
    auto failed = [&](const std::string& why) -> ID3D11ShaderResourceView* {
        std::lock_guard lock(g_mutex);
        if (g_failed.insert(name).second) logf("[textures] %s: %s", utf8(path).c_str(), why.c_str());
        return nullptr;
    };
    std::string file, error;
    DdsImage image;
    if (!readFile(path, file)) return failed("cannot read the file");
    if (!parseDds(file, image, &error)) return failed(error);
    UINT support = 0;
    if (FAILED(device->CheckFormatSupport(image.format, &support)) || !(support & D3D11_FORMAT_SUPPORT_TEXTURE2D))
        return failed("this graphics card cannot sample DXGI format " + std::to_string(image.format));
    std::vector<D3D11_SUBRESOURCE_DATA> levels(image.mips);
    size_t offset = 0;
    for (uint32_t level = 0; level < image.mips; ++level) {
        uint32_t rowBytes = 0, rows = 0;
        surfaceSize(image.format, (std::max)(1u, image.width >> level), (std::max)(1u, image.height >> level), rowBytes, rows);
        levels[level] = {image.data.data() + offset, rowBytes, 0};
        offset += size_t(rowBytes) * rows;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = image.width;
    desc.Height = image.height;
    desc.MipLevels = image.mips;
    desc.ArraySize = 1;
    desc.Format = image.format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, levels.data(), &texture)))
        return failed("cannot create a " + std::to_string(image.width) + "x" + std::to_string(image.height) + " texture");
    ID3D11ShaderResourceView* view = nullptr;
    device->CreateShaderResourceView(texture, nullptr, &view);
    texture->Release();  // the view keeps it
    if (hasMips) *hasMips = image.mips > 1;
    TZ_TRACE("textures", "[textures] replaced %s with %s (%ux%u, %u mips)", name.c_str(), utf8(path).c_str(),
             image.width, image.height, image.mips);
    return view;
}

void dump(const Key& key, DXGI_FORMAT format, uint32_t width, uint32_t height, const void* data, uint32_t rowPitch) {
    if (!host::settings().dumpTextures) return;
    const std::string name = key.name();
    {
        std::lock_guard lock(g_mutex);
        if (!g_dumped.insert(name).second) return;
    }
    std::error_code error;
    const auto directory = dumpDirectory();
    std::filesystem::create_directories(directory, error);
    const auto path = directory / (name + ".dds");
    if (std::filesystem::exists(path, error)) return;  // from an earlier session
    const std::string file = writeDds(format, width, height, data, rowPitch);
    if (file.empty()) return;
    std::ofstream(path, std::ios::binary).write(file.data(), std::streamsize(file.size()));
    if (++g_dumpCount == 1) logf("[textures] dumping new textures to %s", utf8(directory).c_str());
}

}  // namespace tz::gpu::texture_replace
