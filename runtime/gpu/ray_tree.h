#pragma once
// A tree of boxes over triangles (surface area heuristic, 16 bins), laid out for the shader that follows rays
// through it (d3d11/ray_light.cpp, Trace).
#include <cstdint>
#include <vector>

namespace tz::gpu {

struct RayTree {
    // Two children in each: child >= 0 is another node, < 0 is ~((first triangle << 3) | (count - 1)).
    struct Node {
        float low0[3]; int32_t child0;
        float high0[3]; int32_t unused0;
        float low1[3]; int32_t child1;
        float high1[3]; int32_t unused1;
    };
    struct Triangle { float corner[3], side1[3], side2[3]; };
    static constexpr int kMostDeep = 30;  // the shader's stack
    std::vector<Node> nodes;
    std::vector<Triangle> triangles;
    // points: x, y, z each; corners: three for each triangle; skip: triangles to leave out.
    void build(const std::vector<float>& points, const std::vector<uint32_t>& corners, const std::vector<bool>& skip);
};

}  // namespace tz::gpu
