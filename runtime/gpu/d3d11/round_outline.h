#pragma once
// Smoother character outlines ([graphics] smooth_outlines): the triangles of skinned characters are split by the
// GPU and bent along their normals (curved PN triangles, Vlachos et al. 2001), so heads, shoulders and limbs are
// round instead of angular. Where a mesh ends or has a hard edge it stays as it is, or gaps would open.
#include <d3d11.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace tz::gpu {

class RoundOutline {
public:
    // The translated vertex shader of a lit character, also giving each vertex's place and normal; "" for others.
    static std::string vertex(const std::string& hlsl);
    static std::string hull();
    static std::string domain();
    static int vertexWords(const std::string& hlsl);  // words in a vertex of its first stream

    // Which vertices lie on a seam, for the vertex shader (t2); null until a thread has found out.
    // vertices: as the title stores them, words of `swap` order; indices: three for each triangle.
    struct Mesh {
        uint64_t key = 0;
        const uint8_t* vertices = nullptr;
        uint32_t bytes = 0, endian = 0;
        int words = 0;
    };
    ID3D11ShaderResourceView* seams(ID3D11Device* device, const Mesh& mesh, const std::vector<uint32_t>& indices);
    ID3D11ShaderResourceView* known(uint64_t key) const;
    bool asked(uint64_t key) const { return seams_.count(key) != 0; }
    // 1: on a seam. Public for its test.
    static std::vector<uint8_t> findSeams(const std::vector<uint32_t>& vertices, int words, const std::vector<uint32_t>& indices);

private:
    struct Seams {
        std::atomic<ID3D11ShaderResourceView*> view{nullptr};
    };
    std::unordered_map<uint64_t, std::shared_ptr<Seams>> seams_;
};

}  // namespace tz::gpu
