// Texture pack files (runtime/gpu/d3d11/texture_replace.h): dumped DDS files read back with the
// same format, size and pixels; legacy, DX10 and mip-mapped files from other tools parse.
#include "gpu/d3d11/texture_replace.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace tz {
bool traceEnabled(const char*) { return false; }
void logf(const char*, ...) {}
}  // namespace tz

using namespace tz::gpu::texture_replace;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

static void roundTrip(DXGI_FORMAT format, uint32_t width, uint32_t height, const char* what) {
    uint32_t rowBytes = 0, rows = 0;
    expect(surfaceSize(format, width, height, rowBytes, rows), what);
    // A source with padded rows: only rowBytes of each row belong to the image.
    const uint32_t pitch = rowBytes + 12;
    std::vector<uint8_t> source(size_t(pitch) * rows);
    for (size_t i = 0; i < source.size(); ++i) source[i] = uint8_t(i * 37 + 11);
    const std::string file = writeDds(format, width, height, source.data(), pitch);
    DdsImage image;
    std::string error;
    expect(parseDds(file, image, &error), what);
    expect(image.format == format && image.width == width && image.height == height && image.mips == 1, what);
    bool same = image.data.size() == size_t(rowBytes) * rows;
    for (uint32_t row = 0; same && row < rows; ++row)
        same = std::memcmp(image.data.data() + size_t(row) * rowBytes, source.data() + size_t(row) * pitch, rowBytes) == 0;
    expect(same, what);
}

int main() {
    expect(Key{256, 128, 18, 0x0123456789ABCDEFull}.name() == "tex_256x128_f18_0123456789abcdef", "key name");

    roundTrip(DXGI_FORMAT_BC1_UNORM, 256, 128, "DXT1 round trip");
    roundTrip(DXGI_FORMAT_BC2_UNORM, 64, 64, "DXT3 round trip");
    roundTrip(DXGI_FORMAT_BC3_UNORM, 1280, 720, "DXT5 round trip");
    roundTrip(DXGI_FORMAT_BC4_UNORM, 32, 16, "BC4 round trip");
    roundTrip(DXGI_FORMAT_BC5_UNORM, 32, 16, "BC5 round trip");
    roundTrip(DXGI_FORMAT_R8G8B8A8_UNORM, 30, 7, "RGBA8 round trip");
    roundTrip(DXGI_FORMAT_R8_UNORM, 9, 5, "R8 round trip");
    roundTrip(DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 4, "RGBA16F round trip (DX10 header)");
    roundTrip(DXGI_FORMAT_R10G10B10A2_UNORM, 8, 2, "R10G10B10A2 round trip (DX10 header)");

    {  // A BC7 file with a full mip chain, as texconv writes it (DX10 header).
        uint32_t total = 0;
        for (uint32_t level = 0, w = 64, h = 32; level < 7; ++level, w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1) {
            uint32_t rowBytes = 0, rows = 0;
            surfaceSize(DXGI_FORMAT_BC7_UNORM, w, h, rowBytes, rows);
            total += rowBytes * rows;
        }
        std::vector<uint8_t> pixels(total, 0x5A);
        std::string file = writeDds(DXGI_FORMAT_BC7_UNORM, 64, 32, pixels.data(), 256);  // level 0 only
        // Turn it into a 7-level file: mip count + flag, then append the remaining levels.
        uint32_t flags = 0, mips = 7;
        std::memcpy(&flags, file.data() + 8, 4);
        flags |= 0x20000;
        std::memcpy(file.data() + 8, &flags, 4);
        std::memcpy(file.data() + 28, &mips, 4);
        file.append(total - 16 * 8 * 16, '\x5A');
        DdsImage image;
        expect(parseDds(file, image) && image.format == DXGI_FORMAT_BC7_UNORM && image.mips == 7 &&
                   image.data.size() == total,
               "BC7 with mips");
        DdsImage truncated;
        expect(!parseDds(file.substr(0, file.size() - 1), truncated), "truncated file rejected");
    }
    {  // Legacy 32-bit BGRA (Paint.NET, GIMP): masks decide the channel order.
        std::string file = writeDds(DXGI_FORMAT_R8G8B8A8_UNORM, 2, 2, std::string(16, '\x7F').data(), 8);
        const uint32_t bgra[4] = {0xFF0000, 0xFF00, 0xFF, 0xFF000000u};
        std::memcpy(file.data() + 4 + 88, bgra, 16);
        DdsImage image;
        expect(parseDds(file, image) && image.format == DXGI_FORMAT_B8G8R8A8_UNORM, "BGRA masks");
    }
    {
        DdsImage image;
        expect(!parseDds("not a dds file at all, just some text that is long enough to have a header....", image),
               "non-DDS rejected");
    }
    if (failures) return 1;
    std::printf("texture packs: all checks passed\n");
    return 0;
}
