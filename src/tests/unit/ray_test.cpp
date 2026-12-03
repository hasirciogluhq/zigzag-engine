#include "engine/core/ray.hpp"

#include <gtest/gtest.h>

namespace {

using namespace zigzag;

constexpr glm::vec3 kForward{0.0f, 0.0f, -1.0f};

TEST(RaySphere, HitsTheNearSurface) {
    const auto t = raySphere({0.0f, 0.0f, 0.0f}, kForward, {0.0f, 0.0f, -5.0f}, 1.0f, 100.0f);
    ASSERT_TRUE(t.has_value());
    EXPECT_NEAR(*t, 4.0f, 1e-4f);
}

TEST(RaySphere, MissesWhenAimedAwayOrTooFar) {
    EXPECT_FALSE(raySphere({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -5.0f}, 1.0f, 100.0f));
    EXPECT_FALSE(raySphere({0.0f, 0.0f, 0.0f}, kForward, {3.0f, 0.0f, -5.0f}, 1.0f, 100.0f));
    EXPECT_FALSE(raySphere({0.0f, 0.0f, 0.0f}, kForward, {0.0f, 0.0f, -5.0f}, 1.0f, 3.0f));
}

TEST(RaySphere, OriginInsideGivesZero) {
    const auto t = raySphere({0.0f, 0.0f, -5.0f}, kForward, {0.0f, 0.0f, -5.0f}, 1.0f, 100.0f);
    ASSERT_TRUE(t.has_value());
    EXPECT_FLOAT_EQ(*t, 0.0f);
}

// Capsule: feet at the origin, radius 0.3, height 1.8 (the character capsule).
constexpr glm::vec3 kFeet{0.0f};
constexpr float kRadius = 0.3f;
constexpr float kHeight = 1.8f;

TEST(RayCapsule, HitsTheBodyAtTheRadius) {
    const auto t = rayCapsule({0.0f, 1.0f, 5.0f}, kForward, 100.0f, kFeet, kRadius, kHeight);
    ASSERT_TRUE(t.has_value());
    EXPECT_NEAR(*t, 5.0f - kRadius, 1e-4f);
}

TEST(RayCapsule, HitsTheTopCap) {
    const auto t = rayCapsule({0.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}, 100.0f, kFeet, kRadius, kHeight);
    ASSERT_TRUE(t.has_value());
    EXPECT_NEAR(*t, 5.0f - kHeight, 1e-4f);
}

TEST(RayCapsule, MissesAboveBesideAndOutOfRange) {
    EXPECT_FALSE(rayCapsule({0.0f, 2.5f, 5.0f}, kForward, 100.0f, kFeet, kRadius, kHeight));
    EXPECT_FALSE(rayCapsule({1.0f, 1.0f, 5.0f}, kForward, 100.0f, kFeet, kRadius, kHeight));
    EXPECT_FALSE(rayCapsule({0.0f, 1.0f, 5.0f}, kForward, 2.0f, kFeet, kRadius, kHeight));
}

TEST(RayCapsule, OriginInsideGivesZero) {
    const auto t = rayCapsule({0.0f, 1.0f, 0.0f}, kForward, 100.0f, kFeet, kRadius, kHeight);
    ASSERT_TRUE(t.has_value());
    EXPECT_FLOAT_EQ(*t, 0.0f);
}

}  // namespace
