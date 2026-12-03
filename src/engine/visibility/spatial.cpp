#include "engine/visibility/spatial.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace zigzag::visibility {

namespace {

constexpr uint32_t kLeafSize = 4;

glm::vec4 row(const glm::mat4& m, int i) {
    return glm::vec4{m[0][i], m[1][i], m[2][i], m[3][i]};
}

glm::vec3 center(const Bounds_t& box) {
    return (box.min + box.max) * 0.5f;
}

// Builds the subtree of items [first, first + count) and returns its node index.
uint32_t buildNode(Bvh_t& bvh, uint32_t first, uint32_t count) {
    const auto index = static_cast<uint32_t>(bvh.nodes.size());
    bvh.nodes.emplace_back();

    Bounds_t bounds = emptyBounds();
    Bounds_t centers = emptyBounds();
    uint32_t layerMask = 0;
    for (uint32_t i = first; i < first + count; ++i) {
        const BvhItem_t& item = bvh.items[i];
        bounds = merge(bounds, item.bounds);
        centers = merge(centers, Bounds_t{center(item.bounds), center(item.bounds)});
        layerMask |= item.layerMask;
    }

    if (count <= kLeafSize) {
        bvh.nodes[index] = BvhNode_t{bounds, layerMask, first, count, 0};
        return index;
    }

    const glm::vec3 extent = centers.max - centers.min;
    int axis = 0;
    if (extent.y > extent[axis]) axis = 1;
    if (extent.z > extent[axis]) axis = 2;
    const uint32_t middle = first + count / 2;
    const auto begin = bvh.items.begin() + first;
    std::nth_element(begin, bvh.items.begin() + middle, begin + count, [axis](const BvhItem_t& a, const BvhItem_t& b) {
        return center(a.bounds)[axis] < center(b.bounds)[axis];
    });

    buildNode(bvh, first, middle - first);  // the left child is always index + 1
    const uint32_t right = buildNode(bvh, middle, first + count - middle);
    bvh.nodes[index] = BvhNode_t{bounds, layerMask, 0, 0, right};
    return index;
}

}  // namespace

Frustum_t makeFrustum(const glm::mat4& viewProjection) {
    const glm::vec4 r0 = row(viewProjection, 0);
    const glm::vec4 r1 = row(viewProjection, 1);
    const glm::vec4 r2 = row(viewProjection, 2);
    const glm::vec4 r3 = row(viewProjection, 3);
    Frustum_t frustum{{r3 + r0, r3 - r0, r3 + r1, r3 - r1, r2, r3 - r2}};
    for (glm::vec4& plane : frustum.planes) {
        const float length = glm::length(glm::vec3{plane});
        if (length > 0.0f) {
            plane /= length;
        }
    }
    return frustum;
}

bool boxInFrustum(const Frustum_t& frustum, const Bounds_t& box) {
    for (const glm::vec4& plane : frustum.planes) {
        const glm::vec3 corner{plane.x >= 0.0f ? box.max.x : box.min.x,
                               plane.y >= 0.0f ? box.max.y : box.min.y,
                               plane.z >= 0.0f ? box.max.z : box.min.z};
        if (glm::dot(glm::vec3{plane}, corner) + plane.w < 0.0f) {
            return false;
        }
    }
    return true;
}

float distanceToBox(const glm::vec3& point, const Bounds_t& box) {
    return glm::length(point - glm::clamp(point, box.min, box.max));
}

bool boxesOverlap(const Bounds_t& a, const Bounds_t& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y &&
           a.min.z <= b.max.z && b.min.z <= a.max.z;
}

bool validBounds(const Bounds_t& box) {
    for (int axis = 0; axis < 3; ++axis) {
        if (!std::isfinite(box.min[axis]) || !std::isfinite(box.max[axis]) || box.min[axis] > box.max[axis]) {
            return false;
        }
    }
    return true;
}

Bounds_t emptyBounds() {
    constexpr float kInf = std::numeric_limits<float>::infinity();
    return Bounds_t{glm::vec3{kInf}, glm::vec3{-kInf}};
}

Bounds_t merge(const Bounds_t& a, const Bounds_t& b) {
    return Bounds_t{glm::min(a.min, b.min), glm::max(a.max, b.max)};
}

void build(Bvh_t& bvh, std::vector<BvhItem_t> items) {
    bvh.nodes.clear();
    bvh.items = std::move(items);
    if (bvh.items.empty()) {
        return;
    }
    bvh.nodes.reserve(bvh.items.size() * 2 / kLeafSize + 1);
    buildNode(bvh, 0, static_cast<uint32_t>(bvh.items.size()));
}

}  // namespace zigzag::visibility
