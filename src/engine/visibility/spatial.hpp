#pragma once

#include "engine/interface/i_visibility.hpp"

#include <array>
#include <cstdint>
#include <vector>

#include <glm/vec4.hpp>

// Box math, frustum planes and the BVH used for static objects.
namespace zigzag::visibility {

struct Frustum_t {
    std::array<glm::vec4, 6> planes;  // xyz: normal pointing inward, w: distance
};

// Gribb-Hartmann for depth 0..1. viewProjection = projection * view.
[[nodiscard]] Frustum_t makeFrustum(const glm::mat4& viewProjection);
// Kept unless the box is fully outside one plane (the corner farthest along the normal is behind it).
[[nodiscard]] bool boxInFrustum(const Frustum_t& frustum, const Bounds_t& box);
// Distance from the point to the nearest point of the box (0 inside).
[[nodiscard]] float distanceToBox(const glm::vec3& point, const Bounds_t& box);
// Touching counts as overlapping.
[[nodiscard]] bool boxesOverlap(const Bounds_t& a, const Bounds_t& b);
[[nodiscard]] bool validBounds(const Bounds_t& box);
// A box that merges into anything as the other box (min = +inf, max = -inf).
[[nodiscard]] Bounds_t emptyBounds();
[[nodiscard]] Bounds_t merge(const Bounds_t& a, const Bounds_t& b);

struct BvhItem_t {
    Bounds_t bounds;
    uint32_t layerMask = 0;
    uint32_t object = 0;  // the world's slot index
};

// Leaf when count > 0 (items [first, first + count)); otherwise the left child is the next node and the right
// child is `right`. layerMask is the OR of everything below.
struct BvhNode_t {
    Bounds_t bounds;
    uint32_t layerMask = 0;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t right = 0;
};

struct Bvh_t {
    std::vector<BvhNode_t> nodes;
    std::vector<BvhItem_t> items;
};

// Builds from scratch (median split on the longest axis). An empty list gives an empty tree.
void build(Bvh_t& bvh, std::vector<BvhItem_t> items);

// visit(object) for every item in a leaf whose nodes all pass test(bounds, layerMask).
template <typename Test, typename Visit>
void query(const Bvh_t& bvh, const Test& test, const Visit& visit) {
    if (bvh.nodes.empty()) {
        return;
    }
    // Median splits keep the depth near log2(n), far below 64 for any count that fits in memory.
    std::array<uint32_t, 64> stack{};
    uint32_t size = 0;
    stack[size++] = 0;
    while (size > 0) {
        const uint32_t index = stack[--size];
        const BvhNode_t& node = bvh.nodes[index];
        if (!test(node.bounds, node.layerMask)) {
            continue;
        }
        if (node.count > 0) {
            for (uint32_t i = node.first; i < node.first + node.count; ++i) {
                visit(bvh.items[i].object);
            }
            continue;
        }
        stack[size++] = node.right;
        stack[size++] = index + 1;
    }
}

}  // namespace zigzag::visibility
