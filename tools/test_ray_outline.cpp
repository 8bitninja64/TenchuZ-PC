// The ray tree (gpu/ray_tree.h) against testing every triangle, and the seams of smooth_outlines (round_outline.h).
#include "gpu/d3d11/round_outline.h"
#include "gpu/ray_tree.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

using namespace tz::gpu;

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) ++failures, std::printf("FAILED: %s\n", what);
}

static bool hits(const RayTree::Triangle& t, const float* from, const float* way) {
    float corner[3], u[3], v[3];
    const auto* f = reinterpret_cast<const float*>(&t);
    std::memcpy(corner, f, 12), std::memcpy(u, f + 3, 12), std::memcpy(v, f + 6, 12);
    const auto cross = [](const float* a, const float* b, float* o) { o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0]; };
    const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    float h[3], q[3], s[3] = {from[0] - corner[0], from[1] - corner[1], from[2] - corner[2]};
    cross(way, v, h), cross(s, u, q);
    const float whole = dot(u, h);
    if (std::fabs(whole) < 1e-9f) return false;
    const float p = dot(s, h) / whole, r = dot(way, q) / whole;
    return p >= 0 && r >= 0 && p + r <= 1 && dot(v, q) / whole > 0;
}

int main() {
    static_assert(sizeof(RayTree::Node) == 64 && sizeof(RayTree::Triangle) == 36);
    std::mt19937 random(7);
    std::uniform_real_distribution<float> place(-1000, 1000), little(-60, 60);
    std::vector<float> points;
    std::vector<uint32_t> corners;
    for (int i = 0; i < 3000; ++i) {
        const float at[3] = {place(random), place(random), place(random)};
        for (int k = 0; k < 3; ++k) {
            corners.push_back(uint32_t(points.size() / 3));
            for (float a : at) points.push_back(a + little(random));
        }
    }
    RayTree tree;
    tree.build(points, corners, std::vector<bool>(corners.size() / 3, false));
    check(tree.triangles.size() == 3000, "every triangle is in the tree");
    int found = 0;
    bool same = true;
    for (int ray = 0; ray < 2000; ++ray) {
        const float from[3] = {place(random), place(random), place(random)}, to[3] = {place(random), place(random), place(random)};
        float way[3] = {to[0] - from[0], to[1] - from[1], to[2] - from[2]};
        bool brute = false, walked = false;
        for (const auto& t : tree.triangles) brute |= hits(t, from, way);
        std::vector<std::pair<int, int>> stack{{0, 0}};
        int deepest = 0;
        while (!stack.empty()) {
            const auto [node, depth] = stack.back();
            stack.pop_back();
            deepest = (std::max)(deepest, depth);
            if (node < 0) {
                const uint32_t leaf = uint32_t(~node);
                for (uint32_t i = leaf >> 3; i < (leaf >> 3) + (leaf & 7) + 1; ++i) walked |= hits(tree.triangles[i], from, way);
                continue;
            }
            const auto* f = reinterpret_cast<const float*>(&tree.nodes[size_t(node)]);
            for (int child = 0; child < 2; ++child) {
                const float *low = f + child * 8, *high = low + 4;
                float first = 0, last = 1e30f;
                for (int a = 0; a < 3; ++a) {
                    const float x = (low[a] - from[a]) / way[a], y = (high[a] - from[a]) / way[a];
                    first = (std::max)(first, (std::min)(x, y)), last = (std::min)(last, (std::max)(x, y));
                }
                int next;
                std::memcpy(&next, low + 3, 4);
                if (first <= last) stack.push_back({next, depth + 1});
            }
        }
        same &= brute == walked && deepest <= RayTree::kMostDeep;
        found += brute;
    }
    check(same, "the tree finds what testing every triangle finds, within the shader's stack");
    check(found > 100, "the rays hit something");

    // A closed tetrahedron-like fan: two triangles share the edge 0-1, all else is open.
    const auto vertex = [](std::vector<uint32_t>& out, float x, float y, float z, float nx, float ny, float nz) {
        const float v[9] = {x, y, z, 0, nx, ny, nz, 0, 0};
        for (float f : v) { uint32_t w; std::memcpy(&w, &f, 4); out.push_back(w); }
    };
    std::vector<uint32_t> closed;
    const float p[4][3] = {{1, 1, 1}, {-1, -1, 1}, {-1, 1, -1}, {1, -1, -1}};
    for (const auto& a : p) vertex(closed, a[0], a[1], a[2], a[0], a[1], a[2]);
    const std::vector<uint32_t> faces{0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
    check(RoundOutline::findSeams(closed, 9, faces) == std::vector<uint8_t>{0, 0, 0, 0}, "a closed smooth mesh has no seam");
    check(RoundOutline::findSeams(closed, 9, {0, 1, 2, 0, 3, 1}) == std::vector<uint8_t>{1, 1, 1, 1}, "where a mesh ends is a seam");
    std::vector<uint32_t> split = closed;
    vertex(split, 1, 1, 1, 1, 1, 1);  // vertex 0 again, for its texture
    check(RoundOutline::findSeams(split, 9, {0, 1, 2, 4, 3, 1, 0, 2, 3, 1, 3, 2}) == std::vector<uint8_t>{0, 0, 0, 0, 0}, "a split for the texture is no seam");
    split.resize(closed.size());
    vertex(split, 1, 1, 1, 1, 0, 0);  // with another normal
    check(RoundOutline::findSeams(split, 9, {0, 1, 2, 4, 3, 1, 0, 2, 3, 1, 3, 2}) == std::vector<uint8_t>{1, 0, 0, 0, 1}, "a hard edge is a seam");
    if (!failures) std::printf("Ray tree and outline tests passed.\n");
    return failures != 0;
}
