#include "engine/core/math2d.hpp"

#include <gtest/gtest.h>

#include <glm/vec4.hpp>

namespace {

using namespace zigzag;
using namespace zigzag::math2d;

constexpr float kEps = 1e-4f;

void expectNear(glm::vec2 actual, glm::vec2 expected, float eps = kEps) {
    EXPECT_NEAR(actual.x, expected.x, eps);
    EXPECT_NEAR(actual.y, expected.y, eps);
}

// --- rects and circles ---

TEST(Math2D, RectContainsPointsIncludingEdges) {
    const Rect_t rect = rectFromSize({1.0f, 2.0f}, {3.0f, 4.0f});
    EXPECT_TRUE(contains(rect, {1.0f, 2.0f}));
    EXPECT_TRUE(contains(rect, {4.0f, 6.0f}));
    EXPECT_TRUE(contains(rect, {2.5f, 3.0f}));
    EXPECT_FALSE(contains(rect, {0.99f, 3.0f}));
    EXPECT_FALSE(contains(rect, {2.0f, 6.01f}));
    expectNear(center(rect), {2.5f, 4.0f});
    expectNear(size(rectFromCenter({0.0f, 0.0f}, {2.0f, 1.0f})), {4.0f, 2.0f});
}

TEST(Math2D, RectIntersectionAndUnion) {
    const Rect_t a{.min = {0.0f, 0.0f}, .max = {4.0f, 4.0f}};
    const Rect_t b{.min = {2.0f, -1.0f}, .max = {6.0f, 3.0f}};
    const Rect_t far{.min = {10.0f, 10.0f}, .max = {11.0f, 11.0f}};
    EXPECT_TRUE(overlaps(a, b));
    EXPECT_FALSE(overlaps(a, far));

    const auto common = intersection(a, b);
    ASSERT_TRUE(common.has_value());
    expectNear(common->min, {2.0f, 0.0f});
    expectNear(common->max, {4.0f, 3.0f});
    EXPECT_FALSE(intersection(a, far).has_value());

    const Rect_t both = unite(a, far);
    expectNear(both.min, {0.0f, 0.0f});
    expectNear(both.max, {11.0f, 11.0f});
}

TEST(Math2D, CircleTests) {
    const Circle_t circle{.center = {0.0f, 0.0f}, .radius = 2.0f};
    EXPECT_TRUE(contains(circle, {2.0f, 0.0f}));
    EXPECT_FALSE(contains(circle, {1.5f, 1.5f}));
    EXPECT_TRUE(overlaps(circle, Circle_t{.center = {3.9f, 0.0f}, .radius = 2.0f}));
    EXPECT_FALSE(overlaps(circle, Circle_t{.center = {4.1f, 0.0f}, .radius = 2.0f}));

    // Rect beside the circle, at its corner diagonal, and around it.
    EXPECT_TRUE(overlaps(circle, Rect_t{.min = {1.9f, -1.0f}, .max = {3.0f, 1.0f}}));
    EXPECT_FALSE(overlaps(circle, Rect_t{.min = {1.5f, 1.5f}, .max = {3.0f, 3.0f}}));
    EXPECT_TRUE(overlaps(Rect_t{.min = {-5.0f, -5.0f}, .max = {5.0f, 5.0f}}, circle));
}

// --- transforms ---

TEST(Math2D, TransformScalesThenRotatesThenMoves) {
    const Transform2D_t t{.position = {10.0f, 5.0f}, .rotation = 1.57079632679f, .scale = {2.0f, 3.0f}};
    expectNear(apply(t, {1.0f, 0.0f}), {10.0f, 7.0f});   // (2, 0) turned a quarter -> (0, 2)
    expectNear(apply(t, {0.0f, 1.0f}), {7.0f, 5.0f});    // (0, 3) turned a quarter -> (-3, 0)

    const glm::vec4 viaMat4 = toMat4(t, 0.25f) * glm::vec4{1.0f, 1.0f, 0.0f, 1.0f};
    expectNear(glm::vec2{viaMat4}, apply(t, {1.0f, 1.0f}));
    EXPECT_NEAR(viaMat4.z, 0.25f, kEps);
}

// --- tile grids ---

void expectRoundTrip(const Grid_t& grid) {
    for (int y = -5; y <= 5; ++y) {
        for (int x = -5; x <= 5; ++x) {
            const glm::ivec2 tile{x, y};
            EXPECT_EQ(worldToTile(grid, tileToWorld(grid, tile)), tile) << "tile " << x << ", " << y;
        }
    }
}

TEST(Math2D, OrthogonalTiles) {
    const Grid_t grid{.type = EGrid::kOrthogonal, .tileSize = {16.0f, 8.0f}};
    expectNear(tileToWorld(grid, {0, 0}), {8.0f, 4.0f});
    expectNear(tileToWorld(grid, {2, 3}), {40.0f, 28.0f});
    EXPECT_EQ(worldToTile(grid, {15.99f, 7.99f}), glm::ivec2(0, 0));
    EXPECT_EQ(worldToTile(grid, {16.0f, 8.0f}), glm::ivec2(1, 1));
    EXPECT_EQ(worldToTile(grid, {-0.01f, -8.5f}), glm::ivec2(-1, -2));
    expectRoundTrip(grid);
}

TEST(Math2D, IsometricTiles) {
    const Grid_t grid{.type = EGrid::kIsometric, .tileSize = {32.0f, 16.0f}};
    expectNear(tileToWorld(grid, {0, 0}), {0.0f, 8.0f});
    expectNear(tileToWorld(grid, {1, 0}), {16.0f, 16.0f});   // down-right
    expectNear(tileToWorld(grid, {0, 1}), {-16.0f, 16.0f});  // down-left
    expectNear(tileToWorld(grid, {-2, -3}), {16.0f, -32.0f});
    // Just inside the corners of tile (0, 0)'s diamond.
    EXPECT_EQ(worldToTile(grid, {0.0f, 0.1f}), glm::ivec2(0, 0));
    EXPECT_EQ(worldToTile(grid, {15.8f, 8.0f}), glm::ivec2(0, 0));
    EXPECT_EQ(worldToTile(grid, {16.2f, 8.0f}), glm::ivec2(1, -1));
    EXPECT_EQ(worldToTile(grid, {0.0f, -0.1f}), glm::ivec2(-1, -1));
    expectRoundTrip(grid);
}

TEST(Math2D, PointyHexTiles) {
    // Tiled's default pointy hex: 32 x 32, side 16 -> rows 24 apart.
    const Grid_t odd{.type = EGrid::kHexPointy, .tileSize = {32.0f, 32.0f}, .hexSide = 16.0f, .staggerOdd = true};
    expectNear(tileToWorld(odd, {0, 0}), {16.0f, 16.0f});
    expectNear(tileToWorld(odd, {0, 1}), {32.0f, 40.0f});   // odd row moved right by 16
    expectNear(tileToWorld(odd, {0, -1}), {32.0f, -8.0f});  // -1 is odd too
    expectNear(tileToWorld(odd, {-1, 2}), {-16.0f, 64.0f});
    // Between rows 0 and 1 the slanted edges decide: below (0, 0)'s lower-right edge is (0, 1), lower-left (-1, 1).
    EXPECT_EQ(worldToTile(odd, {16.0f, 31.0f}), glm::ivec2(0, 0));   // centre line, still inside (0, 0)
    EXPECT_EQ(worldToTile(odd, {31.0f, 28.0f}), glm::ivec2(0, 1));
    EXPECT_EQ(worldToTile(odd, {1.0f, 28.0f}), glm::ivec2(-1, 1));
    expectRoundTrip(odd);

    const Grid_t even{.type = EGrid::kHexPointy, .tileSize = {32.0f, 32.0f}, .hexSide = 16.0f, .staggerOdd = false};
    expectNear(tileToWorld(even, {0, 0}), {32.0f, 16.0f});
    expectNear(tileToWorld(even, {0, 1}), {16.0f, 40.0f});
    expectRoundTrip(even);
}

TEST(Math2D, FlatHexTiles) {
    const Grid_t grid{.type = EGrid::kHexFlat, .tileSize = {32.0f, 28.0f}, .hexSide = 16.0f, .staggerOdd = true};
    expectNear(tileToWorld(grid, {0, 0}), {16.0f, 14.0f});
    expectNear(tileToWorld(grid, {1, 0}), {40.0f, 28.0f});  // odd column moved down by 14, columns 24 apart
    expectNear(tileToWorld(grid, {-1, -1}), {-8.0f, 0.0f});
    EXPECT_EQ(worldToTile(grid, {30.0f, 1.0f}), glm::ivec2(1, -1));
    EXPECT_EQ(worldToTile(grid, {30.0f, 27.0f}), glm::ivec2(1, 0));
    expectRoundTrip(grid);
}

// Staggered isometric (hex with no flat edge): diamonds whose corners touch.
TEST(Math2D, StaggeredIsometricIsHexWithoutSide) {
    const Grid_t grid{.type = EGrid::kHexPointy, .tileSize = {32.0f, 16.0f}, .hexSide = 0.0f, .staggerOdd = true};
    expectNear(tileToWorld(grid, {0, 1}), {32.0f, 16.0f});
    EXPECT_EQ(worldToTile(grid, {17.0f, 8.0f}), glm::ivec2(0, 0));   // next to (0, 0)'s centre
    EXPECT_EQ(worldToTile(grid, {31.0f, 2.0f}), glm::ivec2(0, -1));  // top-right corner region: row -1 (odd)
    expectRoundTrip(grid);
}

}  // namespace
