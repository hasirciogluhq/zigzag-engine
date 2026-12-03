#include "engine/visibility/occlusion.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace zigzag::visibility {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kMinW = 1e-6;             // a corner nearer than this to the eye plane counts as behind the eye
constexpr double kMaxOccluderNdc = 1000.0;  // occluders reaching farther off-screen are skipped (keeps the math exact enough)
constexpr double kInsideMargin = 0.01;      // pixels: a pixel corner must be this far inside an occluder's edge

// A box projected into buffer pixels (x right, y up) with its depth range.
struct ScreenBox_t {
    std::array<glm::dvec2, 8> points{};
    glm::dvec2 min{kInf};
    glm::dvec2 max{-kInf};
    double minDepth = kInf;
    double maxDepth = -kInf;
    double maxNdc = 0.0;
};

// false if a corner is behind (or on) the eye plane: such a box can neither hide nor be hidden here.
bool project(const glm::mat4& viewProjection, const Bounds_t& box, ScreenBox_t& out) {
    const glm::dmat4 matrix{viewProjection};
    for (int i = 0; i < 8; ++i) {
        const glm::dvec4 corner{(i & 1) != 0 ? box.max.x : box.min.x, (i & 2) != 0 ? box.max.y : box.min.y,
                                (i & 4) != 0 ? box.max.z : box.min.z, 1.0};
        const glm::dvec4 clip = matrix * corner;
        if (!(clip.w > kMinW)) {
            return false;
        }
        const glm::dvec3 ndc = glm::dvec3{clip} / clip.w;
        if (!std::isfinite(ndc.x) || !std::isfinite(ndc.y) || !std::isfinite(ndc.z)) {
            return false;
        }
        const glm::dvec2 pixel{(ndc.x * 0.5 + 0.5) * kOcclusionWidth, (ndc.y * 0.5 + 0.5) * kOcclusionHeight};
        out.points[static_cast<size_t>(i)] = pixel;
        out.min = glm::min(out.min, pixel);
        out.max = glm::max(out.max, pixel);
        out.minDepth = std::min(out.minDepth, ndc.z);
        out.maxDepth = std::max(out.maxDepth, ndc.z);
        out.maxNdc = std::max({out.maxNdc, std::abs(ndc.x), std::abs(ndc.y)});
    }
    return true;
}

// > 0 when b is to the left of the line o -> a (counter-clockwise turn).
double cross(const glm::dvec2& o, const glm::dvec2& a, const glm::dvec2& b) {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

// Counter-clockwise convex hull (Andrew's monotone chain). Returns the number of points written to hull.
uint32_t convexHull(std::array<glm::dvec2, 8> points, std::array<glm::dvec2, 16>& hull) {
    std::ranges::sort(points, [](const glm::dvec2& a, const glm::dvec2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    uint32_t k = 0;
    for (const glm::dvec2& point : points) {
        while (k >= 2 && cross(hull[k - 2], hull[k - 1], point) <= 0.0) {
            --k;
        }
        hull[k++] = point;
    }
    const uint32_t lower = k + 1;
    for (int i = 6; i >= 0; --i) {
        const glm::dvec2& point = points[static_cast<size_t>(i)];
        while (k >= lower && cross(hull[k - 2], hull[k - 1], point) <= 0.0) {
            --k;
        }
        hull[k++] = point;
    }
    return k - 1;  // the last point repeats the first
}

bool insideHull(const std::array<glm::dvec2, 16>& hull, uint32_t count, const glm::dvec2& point) {
    for (uint32_t i = 0; i < count; ++i) {
        const glm::dvec2& a = hull[i];
        const glm::dvec2& b = hull[(i + 1) % count];
        if (cross(a, b, point) < kInsideMargin * glm::length(b - a)) {
            return false;
        }
    }
    return true;
}

}  // namespace

void clearOcclusion(OcclusionBuffer_t& buffer, const glm::mat4& viewProjection) {
    buffer.viewProjection = viewProjection;
    buffer.depth.assign(static_cast<size_t>(kOcclusionWidth) * kOcclusionHeight, kInf);
}

void drawOccluder(OcclusionBuffer_t& buffer, const Bounds_t& box) {
    ScreenBox_t screen;
    if (!project(buffer.viewProjection, box, screen) || screen.maxNdc > kMaxOccluderNdc) {
        return;
    }
    std::array<glm::dvec2, 16> hull{};
    const uint32_t count = convexHull(screen.points, hull);
    if (count < 3) {
        return;
    }
    const int x0 = std::max(0, static_cast<int>(std::floor(screen.min.x)));
    const int x1 = std::min(kOcclusionWidth - 1, static_cast<int>(std::floor(screen.max.x)));
    const int y0 = std::max(0, static_cast<int>(std::floor(screen.min.y)));
    const int y1 = std::min(kOcclusionHeight - 1, static_cast<int>(std::floor(screen.max.y)));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const glm::dvec2 corner{x, y};
            const bool covered = insideHull(hull, count, corner) && insideHull(hull, count, corner + glm::dvec2{1.0, 0.0}) &&
                                 insideHull(hull, count, corner + glm::dvec2{0.0, 1.0}) &&
                                 insideHull(hull, count, corner + glm::dvec2{1.0, 1.0});
            if (covered) {
                double& depth = buffer.depth[static_cast<size_t>(y) * kOcclusionWidth + static_cast<size_t>(x)];
                depth = std::min(depth, screen.maxDepth);
            }
        }
    }
}

bool isOccluded(const OcclusionBuffer_t& buffer, const Bounds_t& box) {
    ScreenBox_t screen;
    if (!project(buffer.viewProjection, box, screen)) {
        return false;
    }
    if (screen.max.x < 0.0 || screen.min.x > kOcclusionWidth || screen.max.y < 0.0 || screen.min.y > kOcclusionHeight) {
        return false;  // off-screen here: the frustum test kept it, so keep it
    }
    const int x0 = static_cast<int>(std::clamp(std::floor(screen.min.x), 0.0, kOcclusionWidth - 1.0));
    const int x1 = static_cast<int>(std::clamp(std::floor(screen.max.x), 0.0, kOcclusionWidth - 1.0));
    const int y0 = static_cast<int>(std::clamp(std::floor(screen.min.y), 0.0, kOcclusionHeight - 1.0));
    const int y1 = static_cast<int>(std::clamp(std::floor(screen.max.y), 0.0, kOcclusionHeight - 1.0));
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            if (!(buffer.depth[static_cast<size_t>(y) * kOcclusionWidth + static_cast<size_t>(x)] < screen.minDepth)) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace zigzag::visibility
