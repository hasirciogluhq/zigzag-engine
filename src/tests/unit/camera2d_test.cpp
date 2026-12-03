#include "engine/core/camera.hpp"  // kPi
#include "engine/core/camera2d.hpp"

#include <gtest/gtest.h>

#include <cmath>

#include <glm/vec4.hpp>

namespace {

using namespace zigzag;

constexpr float kEps = 1e-3f;

void expectNear(glm::vec2 actual, glm::vec2 expected, float eps = kEps) {
    EXPECT_NEAR(actual.x, expected.x, eps);
    EXPECT_NEAR(actual.y, expected.y, eps);
}

CCamera2D makeCamera() {
    CCamera2D camera;
    camera.setViewport({800.0f, 600.0f});
    camera.setPixelsPerUnit(32.0f);
    return camera;
}

TEST(Camera2D, CentreOfTheViewportIsThePosition) {
    CCamera2D camera = makeCamera();
    camera.setPosition({10.0f, -4.0f});
    expectNear(camera.worldToScreen({10.0f, -4.0f}), {400.0f, 300.0f});
    expectNear(camera.screenToWorld({400.0f, 300.0f}), {10.0f, -4.0f});
}

TEST(Camera2D, YUpPutsHigherWorldPointsHigherOnScreen) {
    CCamera2D camera = makeCamera();
    // One unit up = 32 pixels up (screen y down).
    expectNear(camera.worldToScreen({1.0f, 1.0f}), {432.0f, 268.0f});
    camera.setYDown(true);
    expectNear(camera.worldToScreen({1.0f, 1.0f}), {432.0f, 332.0f});
}

TEST(Camera2D, ZoomScalesPixelsPerUnit) {
    CCamera2D camera = makeCamera();
    camera.setZoom(2.0f);
    expectNear(camera.worldToScreen({1.0f, 0.0f}), {464.0f, 300.0f});
}

TEST(Camera2D, RotationTurnsTheWorldTheOtherWay) {
    CCamera2D camera = makeCamera();
    camera.setRotation(kPi * 0.5f);  // camera turned a quarter counter-clockwise: world +x now points down on screen
    const glm::vec2 screen = camera.worldToScreen({1.0f, 0.0f});
    expectNear(screen, {400.0f, 332.0f});
}

TEST(Camera2D, WorldScreenRoundTripsWithZoomRotationAndFlip) {
    for (const bool yDown : {false, true}) {
        CCamera2D camera = makeCamera();
        camera.setYDown(yDown);
        camera.setPosition({3.5f, -7.25f});
        camera.setZoom(1.7f);
        camera.setRotation(0.6f);
        for (const glm::vec2 world : {glm::vec2{0.0f}, glm::vec2{12.0f, 3.0f}, glm::vec2{-5.5f, -9.0f}}) {
            expectNear(camera.screenToWorld(camera.worldToScreen(world)), world);
        }
        for (const glm::vec2 screen : {glm::vec2{0.0f}, glm::vec2{800.0f, 600.0f}, glm::vec2{123.0f, 456.0f}}) {
            expectNear(camera.worldToScreen(camera.screenToWorld(screen)), screen);
        }
    }
}

TEST(Camera2D, ViewProjectionAgreesWithWorldToScreen) {
    for (const bool yDown : {false, true}) {
        CCamera2D camera = makeCamera();
        camera.setYDown(yDown);
        camera.setPosition({2.0f, 1.0f});
        camera.setZoom(1.5f);
        camera.setRotation(-0.4f);
        const glm::vec2 world{4.0f, -3.0f};
        const glm::vec4 clip = camera.viewProjection() * glm::vec4{world, 0.5f, 1.0f};
        const glm::vec2 screen = camera.worldToScreen(world);
        EXPECT_NEAR(clip.x, screen.x / 400.0f - 1.0f, kEps);
        EXPECT_NEAR(clip.y, 1.0f - screen.y / 300.0f, kEps);
        EXPECT_NEAR(clip.z, 0.5f, kEps);
        EXPECT_NEAR(clip.w, 1.0f, kEps);
    }
}

TEST(Camera2D, VisibleRectCoversTheViewport) {
    CCamera2D camera = makeCamera();
    camera.setPosition({10.0f, 5.0f});
    const math2d::Rect_t rect = camera.visibleRect();
    expectNear(rect.min, {10.0f - 12.5f, 5.0f - 9.375f});
    expectNear(rect.max, {10.0f + 12.5f, 5.0f + 9.375f});

    camera.setRotation(kPi * 0.5f);  // a quarter turn swaps the extents
    const math2d::Rect_t turned = camera.visibleRect();
    expectNear(math2d::size(turned), {18.75f, 25.0f});
}

TEST(Camera2D, FollowWithoutSmoothingKeepsTheTargetInTheDeadZone) {
    CCamera2D camera = makeCamera();
    camera.setDeadZone({2.0f, 1.0f});
    camera.follow({1.5f, 0.5f}, 0.016f);  // inside: no move
    expectNear(camera.position(), {0.0f, 0.0f});
    camera.follow({5.0f, -3.0f}, 0.016f);  // outside: just far enough
    expectNear(camera.position(), {3.0f, -2.0f});
}

TEST(Camera2D, SmoothedFollowApproachesAndIsFrameRateIndependent) {
    CCamera2D a = makeCamera();
    CCamera2D b = makeCamera();
    a.setFollowSmoothing(0.25f);
    b.setFollowSmoothing(0.25f);
    a.follow({10.0f, 0.0f}, 0.5f);
    for (int i = 0; i < 50; ++i) {
        b.follow({10.0f, 0.0f}, 0.01f);
    }
    EXPECT_NEAR(a.position().x, 10.0f * (1.0f - std::exp(-2.0f)), kEps);
    EXPECT_NEAR(a.position().x, b.position().x, kEps);
    for (int i = 0; i < 100; ++i) {
        a.follow({10.0f, 0.0f}, 0.1f);
    }
    EXPECT_NEAR(a.position().x, 10.0f, kEps);
}

TEST(Camera2D, BoundsKeepTheViewInside) {
    CCamera2D camera = makeCamera();  // half view 12.5 x 9.375 units
    camera.setBounds({.min = {0.0f, 0.0f}, .max = {100.0f, 50.0f}});
    expectNear(camera.position(), {12.5f, 9.375f});
    camera.setPosition({200.0f, -20.0f});
    expectNear(camera.position(), {87.5f, 9.375f});
    camera.follow({-50.0f, 30.0f}, 0.016f);
    expectNear(camera.position(), {12.5f, 30.0f});

    // A view larger than the bounds is centred.
    camera.setBounds({.min = {0.0f, 0.0f}, .max = {10.0f, 10.0f}});
    expectNear(camera.position(), {5.0f, 5.0f});
    camera.clearBounds();
    camera.setPosition({-100.0f, 0.0f});
    expectNear(camera.position(), {-100.0f, 0.0f});
}

TEST(Camera2D, ShakeDecaysToZero) {
    CCamera2D camera = makeCamera();
    camera.shake(1.0f, 0.5f, 42);
    camera.update(0.013f);
    const float early = glm::length(camera.shakeOffset());
    EXPECT_GT(early, 0.0f);
    EXPECT_LE(early, 1.415f);  // each axis at most the amplitude
    camera.update(0.25f);
    EXPECT_LE(glm::length(camera.shakeOffset()), 1.415f * 0.25f);  // strength (1 - t / duration)^2 < 0.25
    camera.update(0.5f);
    expectNear(camera.shakeOffset(), {0.0f, 0.0f}, 0.0f);
    expectNear(camera.eye(), camera.position(), 0.0f);
}

TEST(Camera2D, ShakeIsDeterministicPerSeed) {
    CCamera2D a = makeCamera();
    CCamera2D b = makeCamera();
    CCamera2D c = makeCamera();
    a.shake(2.0f, 1.0f, 7);
    b.shake(2.0f, 1.0f, 7);
    c.shake(2.0f, 1.0f, 8);
    bool differs = false;
    for (int i = 0; i < 10; ++i) {
        a.update(0.03f);
        b.update(0.03f);
        c.update(0.03f);
        expectNear(a.shakeOffset(), b.shakeOffset(), 0.0f);
        differs = differs || glm::length(a.shakeOffset() - c.shakeOffset()) > 1e-3f;
    }
    EXPECT_TRUE(differs);
}

TEST(Camera2D, PixelSnapUsesWholeZoomAndWholePixels) {
    CCamera2D camera = makeCamera();
    camera.setZoom(2.4f);
    camera.setPixelSnap(true);
    EXPECT_FLOAT_EQ(camera.effectiveZoom(), 2.0f);
    camera.setZoom(0.3f);
    EXPECT_FLOAT_EQ(camera.effectiveZoom(), 1.0f);
    camera.setZoom(2.0f);

    camera.setPosition({1.0f / 64.0f * 10.3f, 0.0f});  // 10.3 screen pixels
    EXPECT_NEAR(camera.eye().x * 64.0f, 10.0f, 1e-4f);
    expectNear(camera.snapToPixel({0.33f, -0.33f}) * 64.0f, {21.0f, -21.0f}, 1e-4f);

    // A snapped world point lands on a whole screen pixel.
    const glm::vec2 screen = camera.worldToScreen(camera.snapToPixel({3.217f, 1.001f}));
    EXPECT_NEAR(screen.x, std::round(screen.x), 1e-3f);
    EXPECT_NEAR(screen.y, std::round(screen.y), 1e-3f);
}

}  // namespace
