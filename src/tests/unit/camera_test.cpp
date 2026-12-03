#include "engine/core/camera.hpp"

#include <gtest/gtest.h>

namespace {

using namespace zigzag;

TEST(Camera, YawZeroLooksDownMinusZAndRightIsPlusX) {
    CCamera camera;
    camera.setAngles(0.0f, 0.0f);
    EXPECT_NEAR(camera.forward().z, -1.0f, 1e-5f);
    EXPECT_NEAR(camera.forward().x, 0.0f, 1e-5f);
    EXPECT_NEAR(camera.right().x, 1.0f, 1e-5f);
}

TEST(Camera, PitchIsClampedToLimit) {
    CCamera camera;
    camera.setAngles(0.0f, 10.0f);
    EXPECT_FLOAT_EQ(camera.pitch(), kPitchLimit);
    camera.addAngles(0.0f, -100.0f);
    EXPECT_FLOAT_EQ(camera.pitch(), -kPitchLimit);
}

TEST(Camera, ClampViewAnglesWrapsYawIntoPiRange) {
    float yaw = 3.0f * kPi;
    float pitch = 0.0f;
    clampViewAngles(yaw, pitch);
    EXPECT_LE(yaw, kPi + 1e-4f);
    EXPECT_GE(yaw, -kPi - 1e-4f);
}

TEST(Camera, ViewMovesThePositionToTheOrigin) {
    CCamera camera;
    camera.setPosition({3.0f, 2.0f, 1.0f});
    const glm::vec4 inView = camera.view() * glm::vec4{3.0f, 2.0f, 1.0f, 1.0f};
    EXPECT_NEAR(inView.x, 0.0f, 1e-5f);
    EXPECT_NEAR(inView.y, 0.0f, 1e-5f);
    EXPECT_NEAR(inView.z, 0.0f, 1e-5f);
}

// Depth range is 0..1 (perspectiveRH_ZO): a point on the near plane maps to 0, on the far plane to 1.
TEST(Camera, ProjectionDepthIsZeroToOne) {
    CCamera camera;
    camera.setPerspective(70.0f, 16.0f / 9.0f, 0.1f, 200.0f);
    camera.setPosition({0.0f, 0.0f, 0.0f});
    camera.setAngles(0.0f, 0.0f);
    const auto depthAt = [&camera](float distance) {
        const glm::vec4 clip = camera.viewProjection() * glm::vec4{0.0f, 0.0f, -distance, 1.0f};
        return clip.z / clip.w;
    };
    EXPECT_NEAR(depthAt(0.1f), 0.0f, 1e-4f);
    EXPECT_NEAR(depthAt(200.0f), 1.0f, 1e-4f);
}

}  // namespace
