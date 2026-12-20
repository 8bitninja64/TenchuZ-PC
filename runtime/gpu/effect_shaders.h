#pragma once
// The shaders of the disc's effect files (DATA/*.FXO) as the GPU receives them, so that they can
// be compiled before playing (gpu/shader_prepare.h). Pixel shaders are loaded as they are stored.
// Vertex shaders are stored without a vertex layout: the title's D3D library fills in their fetch
// instructions for the layout of the mesh being drawn, which bindLayout() reproduces word for word
// (checked against microcode captured in the running game, tools/test_effect_shaders.cpp).
#include "gpu/xenos/ucode.h"

#include <cstdint>
#include <string>
#include <vector>

namespace tz::gpu {

struct EffectShader {
    // One vertex shader input: the fetch instruction (index of its 3 words) that reads it.
    struct Input {
        uint32_t slot = 0, usage = 0, usageIndex = 0;
    };
    xenos::ShaderType type = xenos::ShaderType::Vertex;
    std::vector<uint32_t> words;  // microcode, host-endian
    std::vector<Input> inputs;    // vertex shaders only
};

// D3DDECLUSAGE values used by the title.
enum : uint32_t { kPosition = 0, kBlendWeight = 1, kBlendIndices = 2, kNormal = 3, kTexcoord = 5, kTangent = 6, kColor = 10 };

struct VertexLayout {
    struct Element {
        uint32_t offset = 0;  // dwords
        uint32_t type = 0;    // D3DDECLTYPE (Xbox 360): format, sign, number type and swizzle
        uint32_t usage = 0, usageIndex = 0;
    };
    uint32_t stride = 0;  // dwords
    std::vector<Element> elements;
    const Element* find(uint32_t usage, uint32_t usageIndex) const;
};

// Every shader of an effect file, in file order; empty when the file is not one.
std::vector<EffectShader> readEffect(const std::vector<uint8_t>& file);

// The vertex layouts the title draws with (its own tables and the skinned meshes' 1-4 bones).
const std::vector<VertexLayout>& vertexLayouts();

// Whether the title can draw with this pair: the layout has every input of the shader (meshes
// with one bone per vertex have no blend weights; the library then supplies 0, 0, 0, 1).
bool layoutFits(const EffectShader& shader, const VertexLayout& layout);
std::vector<uint32_t> bindLayout(const EffectShader& shader, const VertexLayout& layout);

}  // namespace tz::gpu
