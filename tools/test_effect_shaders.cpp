// Tests for gpu/effect_shaders.cpp: finding the shaders in an effect file and filling a vertex
// shader's fetch instructions for a layout. Made-up data only; the game's own shaders are checked
// with a player's files, which are never in the repository:
//   test_effect_shaders <DATA folder of the disc> <folder of microcode dumps> [...]
// The dumps (vs_<hash>.bin, ps_<hash>.bin) come from playing with TENCHU_DUMP_SHADERS=<folder>.
#include "gpu/effect_shaders.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>

using namespace tz::gpu;
namespace xenos = tz::xenos;

static int failures = 0;
#define CHECK(condition)                                              \
    do {                                                              \
        if (!(condition)) {                                           \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition); \
            ++failures;                                               \
        }                                                             \
    } while (0)

static void put(std::vector<uint8_t>& out, uint32_t word) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(word >> shift));
}

// A shader container: 6 words, the shader's header, the microcode.
static void putShader(std::vector<uint8_t>& out, bool vertex, const std::vector<uint32_t>& inputs, const std::vector<uint32_t>& code) {
    std::vector<uint32_t> header(11, 0);
    header[7] = uint32_t(inputs.size());
    header.insert(header.end(), inputs.begin(), inputs.end());
    put(out, vertex ? 0x102A0E01u : 0x102A0E00u);
    put(out, uint32_t(6 + header.size()) * 4);
    put(out, uint32_t(code.size()) * 4);
    put(out, 0), put(out, 0), put(out, 6 * 4);
    for (const uint32_t word : header) put(out, word);
    for (const uint32_t word : code) put(out, word);
}

static std::vector<uint8_t> readFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Every recorded shader must be among the ones made from the effect files.
static int checkRecorded(int argc, char** argv) {
    std::set<std::vector<uint32_t>> made;
    for (const auto& entry : std::filesystem::directory_iterator(argv[1])) {
        const auto extension = entry.path().extension();
        if (extension != ".FXO" && extension != ".fxo") continue;
        for (const EffectShader& shader : readEffect(readFile(entry.path()))) {
            if (shader.type == xenos::ShaderType::Pixel) made.insert(shader.words);
            else
                for (const VertexLayout& layout : vertexLayouts())
                    if (layoutFits(shader, layout)) made.insert(bindLayout(shader, layout));
        }
    }
    std::set<std::string> seen;
    int found = 0;
    for (int i = 2; i < argc; ++i)
        for (const auto& entry : std::filesystem::directory_iterator(argv[i])) {
            const std::string name = entry.path().filename().string();
            if (entry.path().extension() != ".bin" || (name.rfind("vs_", 0) != 0 && name.rfind("ps_", 0) != 0) || !seen.insert(name).second) continue;
            const auto bytes = readFile(entry.path());
            std::vector<uint32_t> words;
            for (size_t at = 0; at + 4 <= bytes.size(); at += 4)
                words.push_back(uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 | uint32_t(bytes[at + 2]) << 8 | bytes[at + 3]);
            if (made.count(words)) ++found;
            else std::printf("not among the effect files: %s\n", name.c_str());
        }
    std::printf("%zu shaders made from the effect files; %d of %zu recorded ones among them\n", made.size(), found, seen.size());
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 2) return checkRecorded(argc, argv);

    // One vertex shader with position (slot 1), normal (slot 2) and texture coordinates (slot 3).
    const std::vector<uint32_t> code = {1, 2, 3, 0x10, 0x688, 0, 0x20, 0xA88, 0, 0x30, 0xFC8, 0x80000000u};
    std::vector<uint8_t> file;
    put(file, 0xA3D70141u), put(file, 0);
    putShader(file, false, {}, {7, 8, 9});
    putShader(file, true, {1u | kPosition << 12, 2u | kNormal << 12, 3u | kTexcoord << 12}, code);
    const auto shaders = readEffect(file);
    CHECK(shaders.size() == 2);
    if (shaders.size() != 2) return 1;
    CHECK(shaders[0].type == xenos::ShaderType::Pixel && shaders[0].words == (std::vector<uint32_t>{7, 8, 9}));
    const EffectShader& vertex = shaders[1];
    CHECK(vertex.type == xenos::ShaderType::Vertex && vertex.words == code && vertex.inputs.size() == 3);

    // Position 3 floats, normal 3 floats, texture coordinates 2 floats: 8 dwords in one read.
    const VertexLayout* model = nullptr;
    const VertexLayout* sprite = nullptr;
    for (const VertexLayout& layout : vertexLayouts()) {
        if (layout.elements.size() == 3 && layout.stride == 8 && layout.find(kNormal, 0)) model = &layout;
        if (layout.elements.size() == 2 && layout.stride == 3) sprite = &layout;
    }
    CHECK(model && sprite);
    if (!model || !sprite) return 1;
    CHECK(layoutFits(vertex, *model) && !layoutFits(vertex, *sprite) && !layoutFits(shaders[0], *model));
    const auto bound = bindLayout(vertex, *model);
    CHECK(bound.size() == code.size() && bound[0] == 1 && bound[1] == 2 && bound[2] == 3);
    CHECK(bound[3] == (0x10u | 7u << 27));                             // the first fetch reads all 8 dwords
    CHECK((bound[4] & 1u << 30) == 0 && (bound[7] & 1u << 30) != 0 && (bound[10] & 1u << 30) != 0);
    CHECK(((bound[4] >> 16) & 63) == 0x39 && ((bound[10] >> 16) & 63) == 0x25);
    CHECK((bound[4] & 0xFFF) == 0xA88);                               // x y z, and 1 for the w there is no data for
    CHECK(bound[5] == 8 && bound[8] == (3u << 8 | 8) && bound[11] == (0x80000000u | 6u << 8 | 8));

    // Damaged files give no shaders or fewer, and never read outside the file.
    CHECK(readEffect({}).empty() && readEffect({1, 2, 3, 4, 5, 6, 7, 8}).empty());
    for (size_t size = 0; size < file.size(); ++size) CHECK(readEffect({file.begin(), file.begin() + std::ptrdiff_t(size)}).size() <= 1);
    std::srand(1);
    for (int round = 0; round < 20000; ++round) {
        auto damaged = file;
        for (int k = 0; k < 4; ++k) damaged[4 + size_t(std::rand()) % (damaged.size() - 4)] = uint8_t(std::rand());
        for (const EffectShader& shader : readEffect(damaged))
            for (const VertexLayout& layout : vertexLayouts())
                if (layoutFits(shader, layout)) CHECK(bindLayout(shader, layout).size() == shader.words.size());
    }
    if (!failures) std::printf("effect shader tests passed\n");
    return failures ? 1 : 0;
}
