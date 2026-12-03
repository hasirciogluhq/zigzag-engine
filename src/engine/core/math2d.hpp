#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/mat3x2.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>

// Pure 2D math: rects and circles, 2D transforms, tile grids. Header-only, no state.
// In the sub-namespace math2d because zigzag::Rect_t already exists (i_platform.hpp: display rects in points).
namespace zigzag::math2d {

// --- shapes ---

// Axis-aligned rectangle, min <= max on both axes. Any unit; the axes' direction does not matter.
struct Rect_t {
    glm::vec2 min{0.0f};
    glm::vec2 max{0.0f};
};

struct Circle_t {
    glm::vec2 center{0.0f};
    float radius = 0.0f;
};

[[nodiscard]] inline Rect_t rectFromSize(glm::vec2 position, glm::vec2 size) {
    return {.min = position, .max = position + size};
}

[[nodiscard]] inline Rect_t rectFromCenter(glm::vec2 center, glm::vec2 halfSize) {
    return {.min = center - halfSize, .max = center + halfSize};
}

[[nodiscard]] inline glm::vec2 size(const Rect_t& rect) {
    return rect.max - rect.min;
}

[[nodiscard]] inline glm::vec2 center(const Rect_t& rect) {
    return (rect.min + rect.max) * 0.5f;
}

// Edges count as inside.
[[nodiscard]] inline bool contains(const Rect_t& rect, glm::vec2 point) {
    return point.x >= rect.min.x && point.x <= rect.max.x && point.y >= rect.min.y && point.y <= rect.max.y;
}

[[nodiscard]] inline bool contains(const Circle_t& circle, glm::vec2 point) {
    const glm::vec2 d = point - circle.center;
    return glm::dot(d, d) <= circle.radius * circle.radius;
}

// Touching edges count as overlapping.
[[nodiscard]] inline bool overlaps(const Rect_t& a, const Rect_t& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y;
}

[[nodiscard]] inline bool overlaps(const Circle_t& a, const Circle_t& b) {
    const glm::vec2 d = b.center - a.center;
    const float r = a.radius + b.radius;
    return glm::dot(d, d) <= r * r;
}

[[nodiscard]] inline bool overlaps(const Circle_t& circle, const Rect_t& rect) {
    const glm::vec2 nearest = glm::clamp(circle.center, rect.min, rect.max);
    return contains(circle, nearest);
}

[[nodiscard]] inline bool overlaps(const Rect_t& rect, const Circle_t& circle) {
    return overlaps(circle, rect);
}

// The common part; nullopt when the rects do not overlap. Touching rects give a zero-width rect.
[[nodiscard]] inline std::optional<Rect_t> intersection(const Rect_t& a, const Rect_t& b) {
    if (!overlaps(a, b)) {
        return std::nullopt;
    }
    return Rect_t{.min = glm::max(a.min, b.min), .max = glm::min(a.max, b.max)};
}

// The smallest rect holding both.
[[nodiscard]] inline Rect_t unite(const Rect_t& a, const Rect_t& b) {
    return {.min = glm::min(a.min, b.min), .max = glm::max(a.max, b.max)};
}

// --- transforms ---

// Scale, then rotate (radians, counter-clockwise when +y is up), then move to position.
struct Transform2D_t {
    glm::vec2 position{0.0f};
    float rotation = 0.0f;
    glm::vec2 scale{1.0f};
};

// Columns: x axis, y axis, translation. point' = m * vec3(point, 1).
[[nodiscard]] inline glm::mat3x2 toMat3x2(const Transform2D_t& t) {
    const float c = std::cos(t.rotation);
    const float s = std::sin(t.rotation);
    return {glm::vec2{c, s} * t.scale.x, glm::vec2{-s, c} * t.scale.y, t.position};
}

// The same transform for shaders that take a mat4; z is the depth the result keeps.
[[nodiscard]] inline glm::mat4 toMat4(const Transform2D_t& t, float z = 0.0f) {
    const glm::mat3x2 m = toMat3x2(t);
    glm::mat4 out{1.0f};
    out[0] = glm::vec4{m[0], 0.0f, 0.0f};
    out[1] = glm::vec4{m[1], 0.0f, 0.0f};
    out[3] = glm::vec4{m[2], z, 1.0f};
    return out;
}

[[nodiscard]] inline glm::vec2 apply(const Transform2D_t& t, glm::vec2 point) {
    return toMat3x2(t) * glm::vec3{point, 1.0f};
}

// --- tile grids ---
//
// Coordinates follow Tiled: "map space" is in pixels (the unit of tileSize), x right, y DOWN, and tile (0, 0) is
// the top-left one. Put a map into a +y-up world by negating y, or draw it with CCamera2D::setYDown(true).
// tileToWorld gives a tile's centre; worldToTile the tile whose cell holds the point (any point, negative too).
//
//   kOrthogonal  tile (x, y) covers [x * w, (x + 1) * w) x [y * h, (y + 1) * h).
//   kIsometric   diamonds; the TOP corner of tile (0, 0) is at the origin, x runs down-right, y down-left.
//                (Tiled draws the whole map shifted right by mapHeight * w / 2; add that if you need its pixels.)
//   kHexPointy   pointy-top hexagons in offset rows (Tiled: hexagonal, staggeraxis "y"): every other row is moved
//                right by w / 2. Rows are (h + hexSide) / 2 apart.
//   kHexFlat     flat-top hexagons in offset columns (Tiled: staggeraxis "x"): every other column is moved down by
//                h / 2. Columns are (w + hexSide) / 2 apart.
// staggerOdd: the odd rows (pointy) / columns (flat) are the moved ones (Tiled: staggerindex "odd"), else the even.
// A hex grid with hexSide 0 is Tiled's "staggered" isometric layout.
enum class EGrid : uint8_t { kOrthogonal, kIsometric, kHexPointy, kHexFlat };

struct Grid_t {
    EGrid type = EGrid::kOrthogonal;
    glm::vec2 tileSize{16.0f};  // the cell's bounding box in map pixels (Tiled tilewidth / tileheight)
    float hexSide = 0.0f;       // Tiled hexsidelength: the length of the flat edges along the stagger axis
    bool staggerOdd = true;
};

namespace detail {

[[nodiscard]] inline bool isOdd(int v) {
    return (v & 1) != 0;  // two's complement: right for negatives too
}

// Is this row (pointy) or column (flat) the moved one?
[[nodiscard]] inline bool staggered(const Grid_t& grid, int index) {
    return isOdd(index) == grid.staggerOdd;
}

}  // namespace detail

[[nodiscard]] inline glm::vec2 tileToWorld(const Grid_t& grid, glm::ivec2 tile) {
    const glm::vec2 t{tile};
    const glm::vec2 s = grid.tileSize;
    switch (grid.type) {
        case EGrid::kOrthogonal:
            return (t + 0.5f) * s;
        case EGrid::kIsometric:
            return {(t.x - t.y) * s.x * 0.5f, (t.x + t.y) * s.y * 0.5f + s.y * 0.5f};
        case EGrid::kHexPointy: {
            const float rowStep = (s.y + grid.hexSide) * 0.5f;
            const float shift = detail::staggered(grid, tile.y) ? s.x * 0.5f : 0.0f;
            return {t.x * s.x + s.x * 0.5f + shift, t.y * rowStep + s.y * 0.5f};
        }
        case EGrid::kHexFlat: {
            const float columnStep = (s.x + grid.hexSide) * 0.5f;
            const float shift = detail::staggered(grid, tile.x) ? s.y * 0.5f : 0.0f;
            return {t.x * columnStep + s.x * 0.5f, t.y * s.y + s.y * 0.5f + shift};
        }
    }
    return {};
}

namespace detail {

// Hex picking: the nearest centre among the 3 x 3 tiles around a first guess, with the axis across the stagger
// stretched so the cells become the Voronoi cells of their centres (exact for any w, h, hexSide, not only regular
// hexagons). stretch = w / sqrt(h^2 - side^2) for pointy rows (applied to y), mirrored for flat columns.
[[nodiscard]] inline glm::ivec2 pickHex(const Grid_t& grid, glm::vec2 point) {
    const glm::vec2 s = grid.tileSize;
    const bool pointy = grid.type == EGrid::kHexPointy;
    const float along = pointy ? s.y : s.x;    // the cell size along the stagger axis
    const float across = pointy ? s.x : s.y;
    const float squared = along * along - grid.hexSide * grid.hexSide;
    const float stretch = squared > 0.0f ? across / std::sqrt(squared) : 1.0f;
    const glm::vec2 weight = pointy ? glm::vec2{1.0f, stretch} : glm::vec2{stretch, 1.0f};

    glm::ivec2 guess{0};
    if (pointy) {
        guess.y = static_cast<int>(std::floor(point.y / ((s.y + grid.hexSide) * 0.5f)));
        guess.x = static_cast<int>(std::floor(point.x / s.x));
    } else {
        guess.x = static_cast<int>(std::floor(point.x / ((s.x + grid.hexSide) * 0.5f)));
        guess.y = static_cast<int>(std::floor(point.y / s.y));
    }

    glm::ivec2 best = guess;
    float bestDistance = std::numeric_limits<float>::max();
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const glm::ivec2 candidate = guess + glm::ivec2{dx, dy};
            const glm::vec2 d = (point - tileToWorld(grid, candidate)) * weight;
            const float distance = glm::dot(d, d);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = candidate;
            }
        }
    }
    return best;
}

}  // namespace detail

[[nodiscard]] inline glm::ivec2 worldToTile(const Grid_t& grid, glm::vec2 point) {
    const glm::vec2 s = grid.tileSize;
    switch (grid.type) {
        case EGrid::kOrthogonal:
            return glm::ivec2{glm::floor(point / s)};
        case EGrid::kIsometric: {
            const float u = point.y / s.y + point.x / s.x;
            const float v = point.y / s.y - point.x / s.x;
            return {static_cast<int>(std::floor(u)), static_cast<int>(std::floor(v))};
        }
        case EGrid::kHexPointy:
        case EGrid::kHexFlat:
            return detail::pickHex(grid, point);
    }
    return {};
}

}  // namespace zigzag::math2d
