#include "gpu/effect_shaders.h"

#include <algorithm>
#include <cstddef>

namespace tz::gpu {
namespace {

// Compiled shaders inside an effect: 0x102A0E00 (pixel) or 0x102A0E01 (vertex), the sizes of the
// descriptive part and of the microcode, three words, the offset of the shader's own header.
constexpr uint32_t kPixelMagic = 0x102A0E00, kVertexMagic = 0x102A0E01, kEffectMagic = 0xA3D70141;
constexpr uint32_t kInputCount = 7, kFirstInput = 11;  // words of a vertex shader's header

// D3DDECLTYPE: GPU format in bits 0-5, signed and integer in 8-9, swizzle from bit 10.
constexpr uint32_t kFloat1 = 0x2C83A4, kFloat2 = 0x2C23A5, kFloat3 = 0x2A23B9, kFloat4 = 0x1A23A6,
                   kUbyte4 = 0x1A2286, kColorType = 0x182886;
// An input the layout lacks reads no data: 0, 0, 0, 1 (swizzle 4 4 4 5), one dword at offset 0.
constexpr uint32_t kMissingType = (0xB24u << 10) | 6;

uint32_t dwords(uint32_t type) {
    switch (type & 63) {
    case 0x25: return 2;
    case 0x39: return 3;
    case 0x26: return 4;
    default: return 1;
    }
}

}  // namespace

const VertexLayout::Element* VertexLayout::find(uint32_t usage, uint32_t usageIndex) const {
    for (const Element& e : elements)
        if (e.usage == usage && e.usageIndex == usageIndex) return &e;
    return nullptr;
}

std::vector<EffectShader> readEffect(const std::vector<uint8_t>& file) {
    std::vector<EffectShader> result;
    const size_t count = file.size() / 4;
    const auto word = [&](size_t i) {
        return uint32_t(file[i * 4]) << 24 | uint32_t(file[i * 4 + 1]) << 16 | uint32_t(file[i * 4 + 2]) << 8 | file[i * 4 + 3];
    };
    if (count < 8 || word(0) != kEffectMagic) return result;
    for (size_t i = 1; i + 6 <= count; ++i) {
        const uint32_t magic = word(i);
        if (magic != kPixelMagic && magic != kVertexMagic) continue;
        const size_t described = word(i + 1) / 4, code = word(i + 2) / 4, header = word(i + 5) / 4;
        const size_t left = count - i;
        if (described > left || code > left - described || code < 3 || header >= described) continue;
        EffectShader shader;
        shader.type = magic == kVertexMagic ? xenos::ShaderType::Vertex : xenos::ShaderType::Pixel;
        for (size_t k = 0; k < code; ++k) shader.words.push_back(word(i + described + k));
        if (magic == kVertexMagic) {
            if (header + kFirstInput > described) continue;
            const size_t inputs = word(i + header + kInputCount);
            if (inputs > 16 || header + kFirstInput + inputs > described) continue;
            bool valid = true;
            for (size_t k = 0; k < inputs; ++k) {
                const uint32_t input = word(i + header + kFirstInput + k);
                shader.inputs.push_back({input & 0xFFF, (input >> 12) & 15, (input >> 16) & 15});
                valid = valid && size_t(input & 0xFFF) * 3 + 3 <= code;
            }
            if (!valid) continue;
        }
        i += described + code - 1;
        result.push_back(std::move(shader));
    }
    return result;
}

const std::vector<VertexLayout>& vertexLayouts() {
    static const std::vector<VertexLayout> layouts = [] {
        std::vector<VertexLayout> list;
        struct Item { uint32_t type, usage, index; };
        // Elements follow each other; the stride is their sum unless given.
        const auto add = [&](std::initializer_list<Item> items, uint32_t stride = 0) {
            VertexLayout layout;
            uint32_t offset = 0;
            for (const Item& item : items) {
                layout.elements.push_back({offset, item.type, item.usage, item.index});
                offset += dwords(item.type);
            }
            layout.stride = stride ? stride : offset;
            list.push_back(std::move(layout));
        };
        constexpr Item position{kFloat3, kPosition, 0}, position4{kFloat4, kPosition, 0}, normal{kFloat3, kNormal, 0},
            normal4{kFloat4, kNormal, 0}, color{kColorType, kColor, 0}, uv0{kFloat2, kTexcoord, 0},
            uv1{kFloat2, kTexcoord, 1}, uv2{kFloat2, kTexcoord, 2}, tangent{kFloat4, kTangent, 0},
            bones{kUbyte4, kBlendIndices, 0};
        // Sprites, particles and full-screen passes.
        add({{kFloat2, kPosition, 0}, color});
        add({position, uv0});
        add({position, color});
        add({position, color, uv0});
        add({position4, uv0});
        add({position4, color}, 8);
        add({position4, color, uv0}, 8);
        // Models.
        add({position, normal, uv0});
        add({position, normal, color, uv0});
        add({position, normal, color, uv0, tangent});
        add({position, normal, color, uv0, uv1});
        add({position, normal, color, uv0, uv1, tangent});
        add({position, normal, color, uv0, uv1, uv2, tangent});
        add({position, normal, color, uv0, uv1, uv2}, 19);  // cloth
        add({position4, normal4, uv0}, 12);                 // water
        // Characters: one to four bones per vertex.
        for (const uint32_t weights : {0u, kFloat1, kFloat2, kFloat3}) {
            if (weights) add({position, {weights, kBlendWeight, 0}, bones, normal, uv0});
            else add({position, bones, normal, uv0});
        }
        return list;
    }();
    return layouts;
}

bool layoutFits(const EffectShader& shader, const VertexLayout& layout) {
    if (shader.type != xenos::ShaderType::Vertex) return false;
    for (const auto& input : shader.inputs)
        if (!layout.find(input.usage, input.usageIndex) && input.usage != kBlendWeight) return false;
    return true;
}

std::vector<uint32_t> bindLayout(const EffectShader& shader, const VertexLayout& layout) {
    std::vector<uint32_t> words = shader.words;
    struct Fetch {
        uint32_t offset, type, slot;
        bool present;
    };
    std::vector<Fetch> fetches;
    for (const auto& input : shader.inputs) {
        const auto* element = layout.find(input.usage, input.usageIndex);
        fetches.push_back({element ? element->offset : 0, element ? element->type : kMissingType, input.slot, element != nullptr});
    }
    // The fetches run in the order of their data.
    std::stable_sort(fetches.begin(), fetches.end(), [](const Fetch& a, const Fetch& b) {
        return a.offset != b.offset ? a.offset < b.offset : a.present < b.present;
    });
    // Up to 8 dwords are read at once: a full fetch, then "mini" fetches from the same data.
    uint32_t leadSlot = 0, leadOffset = 0, read = 0;
    for (size_t i = 0; i < fetches.size(); ++i) {
        const Fetch& fetch = fetches[i];
        const uint32_t* source = &shader.words[size_t(fetch.slot) * 3];
        uint32_t swizzle = 0;
        for (uint32_t c = 0; c < 4; ++c) {
            uint32_t select = (source[1] >> (3 * c)) & 7;
            if (select < 4) select = (fetch.type >> (10 + 3 * select)) & 7;
            swizzle |= select << (3 * c);
        }
        const uint32_t slot = shader.inputs[i].slot, end = fetch.offset + dwords(fetch.type);
        const bool mini = i > 0 && end - leadOffset <= 8;
        uint32_t* out = &words[size_t(slot) * 3];
        out[0] = source[0];
        out[1] = (source[1] & ~0x3F3FFFu) | swizzle | ((fetch.type >> 8) & 3) << 12 | (fetch.type & 63) << 16 | (mini ? 1u << 30 : 0);
        out[2] = source[2] | fetch.offset << 8 | layout.stride;
        if (mini) {
            read = (std::max)(read, end - leadOffset);
            uint32_t& lead = words[size_t(leadSlot) * 3];
            lead = (lead & ~(7u << 27)) | (read - 1) << 27;
        } else {
            leadSlot = slot, leadOffset = fetch.offset, read = end - fetch.offset;
        }
    }
    return words;
}

}  // namespace tz::gpu
