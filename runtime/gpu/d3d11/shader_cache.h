#pragma once
// Compiled shaders on disk (<user>/cache/shaders): what the renderer loads while playing and
// what TenchuZ --compile-shaders fills before it. Files are named by the translated source, the
// profile and the compiler flags, so a translator change never reuses stale code.
#include <windows.h>

#include <d3dcompiler.h>

#include "gpu/xenos/translator.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tz::gpu::shader_cache {

// The game's scene composite (hdr.FXO), by microcode hash: it also exists with adjustable effects.
constexpr uint64_t kSceneComposite = 0x7582CB38B8D839B4ull;
// Its source with strengths (1 = the original) for its depth of field (g_alphaTest.w), bloom and star
// glare (g_lighting.z) and blur of earlier frames (g_lighting.w); empty when a place is not found.
std::string adjustableComposite(const std::string& hlsl);
// A pixel shader that smooths its alpha test over the g_alphaTest.z MSAA samples ([graphics]
// smooth_cutouts); empty when the test is not found.
std::string withCoverage(const std::string& hlsl);

// A shader that reads the game's shadow map (fetch constant 8), with a filter for a map
// g_alphaTest.w times finer than the title's 1024 ([graphics] shadow_quality); empty for others.
std::string fineShadows(const std::string& hlsl, const xenos::ShaderInfo& info);

// Animated texture atlases ([graphics] smooth_caustics, gpu/picture_fade.h): whether a vertex shader adds
// the picture's offset (c28), and the pixel shader that blends with the next picture (g_pictureFade: the
// way to it in xy, how much in z); empty when it does not read its texture there.
bool picksPicture(const std::string& vertexHlsl);
std::string blendPictures(const std::string& hlsl);
// Relief on characters ([graphics] character_detail). The title lights them per vertex; this variant takes
// small bumps from the color texture and lights them with the same lights (the vertex shader's constants,
// bound as b2; g_detail: strength, 2 / target size). litCharacter: a vertex shader with those lights.
bool litCharacter(const std::string& vertexHlsl);
std::string characterDetail(const std::string& hlsl, const xenos::ShaderInfo& info);
// Remastered surfaces ([graphics] remastered_surfaces): the lit world shaders with fine wood, plaster and
// stone (surface_maps.h: detail maps in t20, the material map in t21, sampler s13) added to the title's color and normal
// map, and bumps that answer to the lanterns baked into the light map. Empty when the shader is another.
std::string remasteredSurface(const std::string& hlsl, const xenos::ShaderInfo& info);
// Blood on a blade ([extras] bloody_sword): a pixel shader of a rigid mesh whose color picture is the first
// texture. g_blade[0..2]: rows from (ndc x * w, ndc y * w, w, 1) to the blade's own space; [3]: amount, the
// blade's length, 2 / target size. Empty when the shader is another kind.
std::string bloodyBlade(const std::string& hlsl);
constexpr uint64_t kPictureShader = 0x24B4609EA06718B1ull;  // the one the stages use (K2XMesh.FXO)

const std::filesystem::path& directory();
// FNV-1a over the microcode words: the name of a shader everywhere in the renderer.
uint64_t microcodeHash(const std::vector<uint32_t>& words);
UINT compileFlags();
std::filesystem::path file(const std::string& hlsl, const char* profile);
// Compiles, or loads the bytecode from the disk. `loaded` tells which.
ID3DBlob* compile(const std::string& hlsl, const char* profile, ID3DBlob** errors, bool* loaded = nullptr);

// Compiles the shaders of the disc's effect files into the cache, for every vertex layout the
// title draws with, on all processor cores but one at low priority. read(path, bytes) reads a disc
// file; progress(done, total) is called from this thread. Shaders already in the cache are kept.
struct Prepared {
    int total = 0, compiled = 0, failed = 0;
    std::string problem;  // why nothing could be prepared
};
Prepared prepare(const std::function<bool(const std::string&, std::vector<uint8_t>&)>& read,
                 const std::function<void(int done, int total)>& progress);

}  // namespace tz::gpu::shader_cache
