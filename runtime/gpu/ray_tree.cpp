#include "gpu/ray_tree.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace tz::gpu {
namespace {

struct Box {
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
    void add(const float* p) {
        for (int i = 0; i < 3; ++i) low[i] = (std::min)(low[i], p[i]), high[i] = (std::max)(high[i], p[i]);
    }
    void add(const Box& b) { add(b.low), add(b.high); }
    float area() const {
        const float x = high[0] - low[0], y = high[1] - low[1], z = high[2] - low[2];
        return x < 0.0f ? 0.0f : x * y + y * z + z * x;
    }
};
struct Item {
    Box box;
    float middle[3];
    uint32_t triangle;
};
constexpr int kBins = 16;

struct Builder {
    std::vector<Item> items;
    std::vector<RayTree::Node>& nodes;

    int32_t make(uint32_t first, uint32_t last, int deep) {
        const uint32_t count = last - first;
        if (count <= 4) return ~int32_t(first << 3 | (count - 1));
        Box middles;
        for (uint32_t i = first; i < last; ++i) middles.add(items[i].middle);
        // Halves from some depth on: the shader's stack has an end.
        float best = 1e30f;
        int axis = -1, split = 0;
        const auto bin = [&](const Item& item, int a) {
            return (std::min)(kBins - 1, int((item.middle[a] - middles.low[a]) / (middles.high[a] - middles.low[a]) * float(kBins)));
        };
        if (deep < RayTree::kMostDeep - 19)
            for (int a = 0; a < 3; ++a) {
                if (middles.high[a] - middles.low[a] < 1e-3f) continue;
                Box boxes[kBins];
                uint32_t counts[kBins] = {};
                for (uint32_t i = first; i < last; ++i) {
                    const int b = bin(items[i], a);
                    boxes[b].add(items[i].box), ++counts[b];
                }
                float right[kBins];
                uint32_t rightCount[kBins], sum = 0;
                Box box;
                for (int b = kBins - 1; b > 0; --b) {
                    if (counts[b]) box.add(boxes[b]);
                    sum += counts[b], right[b] = box.area(), rightCount[b] = sum;
                }
                box = {}, sum = 0;
                for (int b = 0; b < kBins - 1; ++b) {
                    if (counts[b]) box.add(boxes[b]);
                    sum += counts[b];
                    if (!sum || !rightCount[b + 1]) continue;
                    const float cost = box.area() * float(sum) + right[b + 1] * float(rightCount[b + 1]);
                    if (cost < best) best = cost, axis = a, split = b;
                }
            }
        uint32_t middle = first + count / 2;
        if (axis >= 0) {
            middle = uint32_t(std::partition(items.begin() + first, items.begin() + last, [&](const Item& item) { return bin(item, axis) <= split; }) - items.begin());
        } else {
            int a = 0;
            for (int i = 1; i < 3; ++i)
                if (middles.high[i] - middles.low[i] > middles.high[a] - middles.low[a]) a = i;
            std::nth_element(items.begin() + first, items.begin() + middle, items.begin() + last,
                             [a](const Item& p, const Item& q) { return p.middle[a] < q.middle[a]; });
        }
        const size_t at = nodes.size();
        nodes.emplace_back();
        Box box0, box1;
        for (uint32_t i = first; i < middle; ++i) box0.add(items[i].box);
        for (uint32_t i = middle; i < last; ++i) box1.add(items[i].box);
        const int32_t child0 = make(first, middle, deep + 1), child1 = make(middle, last, deep + 1);
        RayTree::Node& node = nodes[at];
        std::memcpy(node.low0, box0.low, 12), std::memcpy(node.high0, box0.high, 12);
        std::memcpy(node.low1, box1.low, 12), std::memcpy(node.high1, box1.high, 12);
        node.child0 = child0, node.child1 = child1, node.unused0 = node.unused1 = 0;
        return int32_t(at);
    }
};

}  // namespace

void RayTree::build(const std::vector<float>& points, const std::vector<uint32_t>& corners, const std::vector<bool>& skip) {
    nodes.clear(), triangles.clear();
    Builder builder{{}, nodes};
    builder.items.reserve(corners.size() / 3);
    for (uint32_t t = 0; size_t(t) * 3 + 2 < corners.size(); ++t) {
        if (t < skip.size() && skip[t]) continue;
        Item item;
        item.triangle = t;
        for (int i = 0; i < 3; ++i) item.box.add(&points[size_t(corners[size_t(t) * 3 + size_t(i)]) * 3]);
        for (int i = 0; i < 3; ++i) item.middle[i] = 0.5f * (item.box.low[i] + item.box.high[i]);
        builder.items.push_back(item);
    }
    if (builder.items.size() <= 4) return;  // no stage
    nodes.reserve(builder.items.size());
    builder.make(0, uint32_t(builder.items.size()), 0);
    triangles.reserve(builder.items.size());
    for (const Item& item : builder.items) {
        const float* p[3];
        for (int i = 0; i < 3; ++i) p[i] = &points[size_t(corners[size_t(item.triangle) * 3 + size_t(i)]) * 3];
        Triangle t;
        for (int i = 0; i < 3; ++i) t.corner[i] = p[0][i], t.side1[i] = p[1][i] - p[0][i], t.side2[i] = p[2][i] - p[0][i];
        triangles.push_back(t);
    }
}

}  // namespace tz::gpu
