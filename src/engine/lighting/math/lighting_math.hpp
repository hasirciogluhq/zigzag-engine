#pragma once

// Pure maths of lighting.dll: clusters, cascades, shadow matrices, atlas packing. Header-only (no state, glm only),
// so the module and the tests share one copy. The HLSL side (assets/shaders/lighting.hlsli) mirrors clusterIndex.

#include "engine/interface/i_lighting.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/common.hpp>
#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/matrix.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag::lighting {

struct Box_t {
    glm::vec3 min{0.0f};
    glm::vec3 max{0.0f};
};

// --- clusters ---

// View depth (positive, metres) where a slice starts; slice == slices gives farPlane.
[[nodiscard]] inline float sliceDepth(const ClusterGrid_t& grid, uint32_t slice) {
    const float t = static_cast<float>(slice) / static_cast<float>(grid.slices);
    return grid.nearPlane * std::pow(grid.farPlane / grid.nearPlane, t);
}

// log(depth) * scale + bias = slice (the two numbers lighting.hlsli gets).
[[nodiscard]] inline glm::vec2 sliceScaleBias(const ClusterGrid_t& grid) {
    const float logRatio = std::log(grid.farPlane / grid.nearPlane);
    const float scale = static_cast<float>(grid.slices) / logRatio;
    return {scale, -std::log(grid.nearPlane) * scale};
}

// The slice of a view depth, clamped into the grid.
[[nodiscard]] inline uint32_t depthSlice(const ClusterGrid_t& grid, float depth) {
    const glm::vec2 sb = sliceScaleBias(grid);
    const float slice = std::floor(std::log(std::max(depth, grid.nearPlane)) * sb.x + sb.y);
    return static_cast<uint32_t>(std::clamp(slice, 0.0f, static_cast<float>(grid.slices - 1)));
}

// The cluster of a view-space position (tiles from the projected position, clamped to the screen).
[[nodiscard]] inline uint32_t clusterIndex(const ClusterGrid_t& grid, const glm::mat4& projection, const glm::vec3& viewPosition) {
    const glm::vec4 clip = projection * glm::vec4{viewPosition, 1.0f};
    const float w = std::max(clip.w, 1e-6f);
    const float ndcX = clip.x / w;
    const float ndcY = clip.y / w;
    const auto tile = [](float value, uint32_t count) {
        return static_cast<uint32_t>(std::clamp(std::floor(value * static_cast<float>(count)), 0.0f, static_cast<float>(count - 1)));
    };
    const uint32_t x = tile(ndcX * 0.5f + 0.5f, grid.tilesX);
    const uint32_t y = tile(0.5f - ndcY * 0.5f, grid.tilesY);
    const uint32_t z = depthSlice(grid, -viewPosition.z);
    return x + grid.tilesX * (y + grid.tilesY * z);
}

// The view-space point at NDC (x, y) and view depth `depth` (perspective or orthographic projection, no skew).
[[nodiscard]] inline glm::vec3 unprojectAtDepth(const glm::mat4& projection, float ndcX, float ndcY, float depth) {
    const float z = -depth;
    const float w = projection[2][3] * z + projection[3][3];
    const float x = (ndcX * w - projection[2][0] * z - projection[3][0]) / projection[0][0];
    const float y = (ndcY * w - projection[2][1] * z - projection[3][1]) / projection[1][1];
    return {x, y, z};
}

// View-space box around one froxel (the box of its 8 corners).
[[nodiscard]] inline Box_t clusterBounds(const ClusterGrid_t& grid, const glm::mat4& projection, uint32_t x, uint32_t y, uint32_t slice) {
    const float x0 = -1.0f + 2.0f * static_cast<float>(x) / static_cast<float>(grid.tilesX);
    const float x1 = -1.0f + 2.0f * static_cast<float>(x + 1) / static_cast<float>(grid.tilesX);
    const float y0 = 1.0f - 2.0f * static_cast<float>(y + 1) / static_cast<float>(grid.tilesY);  // row 0 at the top
    const float y1 = 1.0f - 2.0f * static_cast<float>(y) / static_cast<float>(grid.tilesY);
    const std::array<float, 2> depths{sliceDepth(grid, slice), sliceDepth(grid, slice + 1)};
    Box_t box{glm::vec3{1e30f}, glm::vec3{-1e30f}};
    for (const float depth : depths) {
        for (const float nx : {x0, x1}) {
            for (const float ny : {y0, y1}) {
                const glm::vec3 corner = unprojectAtDepth(projection, nx, ny, depth);
                box.min = glm::min(box.min, corner);
                box.max = glm::max(box.max, corner);
            }
        }
    }
    return box;
}

[[nodiscard]] inline bool sphereTouchesBox(const glm::vec3& center, float radius, const Box_t& box) {
    const glm::vec3 closest = glm::clamp(center, box.min, box.max);
    const glm::vec3 d = center - closest;
    return glm::dot(d, d) <= radius * radius;
}

// --- frustum ---

// Six planes (xyz normal pointing inside, w distance) of a depth 0..1 view-projection.
[[nodiscard]] inline std::array<glm::vec4, 6> frustumPlanes(const glm::mat4& viewProjection) {
    const glm::mat4 m = glm::transpose(viewProjection);
    std::array<glm::vec4, 6> planes{m[3] + m[0], m[3] - m[0], m[3] + m[1], m[3] - m[1], m[2], m[3] - m[2]};
    for (glm::vec4& plane : planes) {
        plane /= std::max(glm::length(glm::vec3{plane}), 1e-12f);
    }
    return planes;
}

[[nodiscard]] inline bool sphereInFrustum(const std::array<glm::vec4, 6>& planes, const glm::vec3& center, float radius) {
    return std::ranges::all_of(planes, [&](const glm::vec4& p) { return glm::dot(glm::vec3{p}, center) + p.w >= -radius; });
}

// --- cascades ---

// count + 1 view depths from nearPlane to distance: the "practical" split (lambda blends logarithmic and uniform).
[[nodiscard]] inline std::array<float, kLightingMaxCascades + 1> cascadeSplits(float nearPlane, float distance, uint32_t count,
                                                                             float lambda = 0.75f) {
    std::array<float, kLightingMaxCascades + 1> splits{};
    count = std::clamp(count, 1u, kLightingMaxCascades);
    nearPlane = std::max(nearPlane, 1e-3f);
    distance = std::max(distance, nearPlane * 1.001f);
    splits[0] = nearPlane;
    for (uint32_t i = 1; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(count);
        const float logSplit = nearPlane * std::pow(distance / nearPlane, t);
        const float uniformSplit = nearPlane + (distance - nearPlane) * t;
        splits[i] = lambda * logSplit + (1.0f - lambda) * uniformSplit;
    }
    splits[count] = distance;
    return splits;
}

// World-space corners of the camera frustum between two view depths.
[[nodiscard]] inline std::array<glm::vec3, 8> frustumSliceCorners(const glm::mat4& view, const glm::mat4& projection, float nearDepth,
                                                                  float farDepth) {
    const glm::mat4 toWorld = glm::inverse(view);
    std::array<glm::vec3, 8> corners{};
    uint32_t i = 0;
    for (const float depth : {nearDepth, farDepth}) {
        for (const float nx : {-1.0f, 1.0f}) {
            for (const float ny : {-1.0f, 1.0f}) {
                corners[i++] = glm::vec3{toWorld * glm::vec4{unprojectAtDepth(projection, nx, ny, depth), 1.0f}};
            }
        }
    }
    return corners;
}

[[nodiscard]] inline glm::vec3 safeDirection(const glm::vec3& direction) {
    const float length = glm::length(direction);
    return length > 1e-6f ? direction / length : glm::vec3{0.0f, -1.0f, 0.0f};
}

[[nodiscard]] inline glm::vec3 upFor(const glm::vec3& direction) {
    return std::abs(direction.y) > 0.99f ? glm::vec3{0.0f, 0.0f, 1.0f} : glm::vec3{0.0f, 1.0f, 0.0f};
}

struct ShadowMatrix_t {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::mat4 viewProjection{1.0f};
    glm::vec3 eye{0.0f};
    float texelWorld = 0.0f;  // metres per texel (orthographic) or per texel at 1 m (perspective)
    float depthRange = 1.0f;  // far - near of the projection (metres)
};

// An orthographic view for a cascade: the bounding sphere of the slice corners (radius rounded up, so it does not
// change with the camera's rotation), its centre snapped to whole texels in a light space anchored at the world origin
// (so a moving camera moves the map by whole texels: no shimmering). casterDistance pulls the near plane toward the
// light so casters outside the slice still cast.
[[nodiscard]] inline ShadowMatrix_t cascadeMatrix(std::span<const glm::vec3> corners, const glm::vec3& lightDirection, uint32_t resolution,
                                                  float casterDistance) {
    glm::vec3 center{0.0f};
    for (const glm::vec3& corner : corners) {
        center += corner;
    }
    center /= static_cast<float>(std::max<size_t>(corners.size(), 1));
    float radius = 0.0f;
    for (const glm::vec3& corner : corners) {
        radius = std::max(radius, glm::length(corner - center));
    }
    radius = std::ceil(radius * 16.0f) / 16.0f;

    const glm::vec3 dir = safeDirection(lightDirection);
    const glm::mat4 rotation = glm::lookAtRH(glm::vec3{0.0f}, dir, upFor(dir));
    const float texel = 2.0f * radius / static_cast<float>(std::max(resolution, 1u));
    glm::vec3 lightCenter{rotation * glm::vec4{center, 1.0f}};
    lightCenter.x = std::floor(lightCenter.x / texel) * texel;
    lightCenter.y = std::floor(lightCenter.y / texel) * texel;

    ShadowMatrix_t result;
    result.view = rotation;
    // View space looks down -Z: a point at light-space z is at depth -z.
    const float nearDepth = -lightCenter.z - radius - casterDistance;
    const float farDepth = -lightCenter.z + radius;
    result.projection = glm::orthoRH_ZO(lightCenter.x - radius, lightCenter.x + radius, lightCenter.y - radius, lightCenter.y + radius,
                                        nearDepth, farDepth);
    result.viewProjection = result.projection * result.view;
    result.eye = glm::vec3{glm::inverse(rotation) * glm::vec4{lightCenter.x, lightCenter.y, -nearDepth, 1.0f}};
    result.texelWorld = texel;
    result.depthRange = farDepth - nearDepth;
    return result;
}

// A perspective view from `position` along `direction` (spot lights and point light faces).
[[nodiscard]] inline ShadowMatrix_t perspectiveShadow(const glm::vec3& position, const glm::vec3& direction, const glm::vec3& up,
                                                      float fovRadians, float range, uint32_t resolution) {
    ShadowMatrix_t result;
    const float nearPlane = std::max(0.05f, range * 0.01f);
    result.view = glm::lookAtRH(position, position + safeDirection(direction), up);
    result.projection = glm::perspectiveRH_ZO(fovRadians, 1.0f, nearPlane, std::max(range, nearPlane * 2.0f));
    result.viewProjection = result.projection * result.view;
    result.eye = position;
    result.texelWorld = 2.0f * std::tan(fovRadians * 0.5f) / static_cast<float>(std::max(resolution, 1u));
    result.depthRange = range - nearPlane;
    return result;
}

[[nodiscard]] inline ShadowMatrix_t spotShadow(const LightSource_t& light, uint32_t resolution) {
    const glm::vec3 dir = safeDirection(light.direction);
    const float fov = std::clamp(2.0f * light.outerCone + 0.1f, 0.1f, 3.0f);
    return perspectiveShadow(light.position, dir, upFor(dir), fov, light.range, resolution);
}

// Face order +X, -X, +Y, -Y, +Z, -Z (lightingPointFace in lighting.hlsli).
[[nodiscard]] inline ShadowMatrix_t pointFaceShadow(const glm::vec3& position, float range, uint32_t face, uint32_t resolution) {
    static constexpr std::array<glm::vec3, 6> kDirections{glm::vec3{1, 0, 0}, glm::vec3{-1, 0, 0}, glm::vec3{0, 1, 0},
                                                          glm::vec3{0, -1, 0}, glm::vec3{0, 0, 1}, glm::vec3{0, 0, -1}};
    static constexpr std::array<glm::vec3, 6> kUps{glm::vec3{0, -1, 0}, glm::vec3{0, -1, 0}, glm::vec3{0, 0, 1},
                                                   glm::vec3{0, 0, -1}, glm::vec3{0, -1, 0}, glm::vec3{0, -1, 0}};
    return perspectiveShadow(position, kDirections[face % 6], kUps[face % 6], 3.14159265f * 0.5f, range, resolution);
}

// World -> (atlas u, atlas v, depth) after the divide by w: the view-projection followed by the rectangle's
// placement in the atlas (v down, like texture rows).
[[nodiscard]] inline glm::mat4 atlasMatrix(const glm::mat4& viewProjection, const ShadowRect_t& rect, uint32_t atlasSize) {
    const float size = static_cast<float>(std::max(atlasSize, 1u));
    const float sx = static_cast<float>(rect.width) / size;
    const float sy = static_cast<float>(rect.height) / size;
    const float ox = static_cast<float>(rect.x) / size;
    const float oy = static_cast<float>(rect.y) / size;
    glm::mat4 toAtlas{1.0f};
    toAtlas[0][0] = 0.5f * sx;
    toAtlas[1][1] = -0.5f * sy;
    toAtlas[3][0] = ox + 0.5f * sx;
    toAtlas[3][1] = oy + 0.5f * sy;
    return toAtlas * viewProjection;
}

// --- atlas packing ---

[[nodiscard]] inline uint32_t floorPowerOfTwo(uint32_t value) {
    uint32_t result = 1;
    while (result * 2 <= value && result < (1u << 30)) {
        result *= 2;
    }
    return result;
}

[[nodiscard]] inline uint32_t ceilPowerOfTwo(uint32_t value) {
    uint32_t result = 1;
    while (result < value && result < (1u << 30)) {
        result *= 2;
    }
    return result;
}

// Free squares of a power-of-two atlas. Squares are split in four as needed (a quadtree), so two placed squares
// never overlap and every square stays inside the atlas.
struct AtlasSpace_t {
    uint32_t size = 0;
    std::vector<ShadowRect_t> free;
};

[[nodiscard]] inline AtlasSpace_t atlasSpace(uint32_t size) {
    AtlasSpace_t space;
    space.size = floorPowerOfTwo(std::max(size, 1u));
    space.free.push_back({0, 0, space.size, space.size});
    return space;
}

// One square of `size` (rounded up to a power of two): the smallest free square that holds it, split down.
[[nodiscard]] inline ShadowRect_t allocateSquare(AtlasSpace_t& space, uint32_t size) {
    size = ceilPowerOfTwo(std::max(size, 1u));
    size_t best = space.free.size();
    for (size_t i = 0; i < space.free.size(); ++i) {
        const ShadowRect_t& r = space.free[i];
        if (r.width < size) {
            continue;
        }
        if (best == space.free.size()) {
            best = i;
            continue;
        }
        const ShadowRect_t& b = space.free[best];
        if (r.width < b.width || (r.width == b.width && (r.y < b.y || (r.y == b.y && r.x < b.x)))) {
            best = i;
        }
    }
    if (best == space.free.size()) {
        return {};
    }
    ShadowRect_t rect = space.free[best];
    space.free.erase(space.free.begin() + static_cast<std::ptrdiff_t>(best));
    while (rect.width > size) {
        const uint32_t half = rect.width / 2;
        space.free.push_back({rect.x + half, rect.y, half, half});
        space.free.push_back({rect.x, rect.y + half, half, half});
        space.free.push_back({rect.x + half, rect.y + half, half, half});
        rect.width = rect.height = half;
    }
    return rect;
}

// `count` squares of `size`, all or none (a point light's six faces). Appends them to out; false: nothing changed.
inline bool allocateGroup(AtlasSpace_t& space, uint32_t size, uint32_t count, std::vector<ShadowRect_t>& out) {
    AtlasSpace_t trial = space;
    std::vector<ShadowRect_t> placed;
    for (uint32_t i = 0; i < count; ++i) {
        const ShadowRect_t rect = allocateSquare(trial, size);
        if (rect.width == 0) {
            return false;
        }
        placed.push_back(rect);
    }
    space = std::move(trial);
    out.insert(out.end(), placed.begin(), placed.end());
    return true;
}

struct AtlasRequest_t {
    uint32_t size = 0;   // pixels (rounded up to a power of two)
    uint32_t count = 1;  // squares that must all fit (6 for a point light)
};

// Requests in priority order (highest first); a request that does not fit gets width-0 rects and later, smaller ones
// may still fit. Result: per request its rects (count each), in order.
[[nodiscard]] inline std::vector<ShadowRect_t> packAtlas(uint32_t atlasSize, std::span<const AtlasRequest_t> requests) {
    AtlasSpace_t space = atlasSpace(atlasSize);
    std::vector<ShadowRect_t> rects;
    for (const AtlasRequest_t& request : requests) {
        if (!allocateGroup(space, request.size, request.count, rects)) {
            rects.insert(rects.end(), request.count, ShadowRect_t{});
        }
    }
    return rects;
}

}  // namespace zigzag::lighting
