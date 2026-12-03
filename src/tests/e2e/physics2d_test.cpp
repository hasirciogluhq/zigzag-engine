#include "engine/interface/i_physics2d.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <tuple>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

namespace {

using namespace zigzag;

constexpr float kDt = 1.0f / 60.0f;
constexpr float kGravity = 20.0f;  // the platformer gravity the mover tests put in the velocity

int stepsFor(float seconds) { return static_cast<int>(seconds / kDt + 0.5f); }

bool samePair(Body2DHandle_t a, Body2DHandle_t b, Body2DHandle_t x, Body2DHandle_t y) {
    return (a == x && b == y) || (a == y && b == x);
}

IPhysics2DFactory* factory() { return e2e::interfaceOf<IPhysics2DFactory>("physics2d", kPhysics2DFactoryInterface); }

// A fresh world per test (default variables: gravity -10).
class Physics2D : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(factory(), nullptr);
        world = factory()->createWorld({});
        ASSERT_NE(world, nullptr);
    }

    void TearDown() override {
        if (world != nullptr) {
            factory()->destroyWorld(world);
        }
    }

    void run(float seconds) const {
        for (int i = 0; i < stepsFor(seconds); ++i) {
            world->step(kDt);
        }
    }

    // A static slab whose top is at y = top, from x = -50 to 50.
    Body2DHandle_t addGround(float top = 0.0f, const Shape2DDesc_t& desc = {}) const {
        const Body2DHandle_t body = world->createBody({.position = {0.0f, top - 0.5f}});
        EXPECT_NE(world->addBox(body, {50.0f, 0.5f}, {0.0f, 0.0f}, 0.0f, desc), 0u);
        return body;
    }

    Body2DHandle_t addStaticBox(const glm::vec2& center, const glm::vec2& halfExtents, const Shape2DDesc_t& desc = {}) const {
        const Body2DHandle_t body = world->createBody({.position = center});
        EXPECT_NE(world->addBox(body, halfExtents, {0.0f, 0.0f}, 0.0f, desc), 0u);
        return body;
    }

    Body2DHandle_t addDynamicBox(const glm::vec2& center, const Shape2DDesc_t& desc = {}, float half = 0.5f) const {
        const Body2DHandle_t body = world->createBody({.type = EBody2DType::kDynamic, .position = center});
        EXPECT_NE(world->addBox(body, {half, half}, {0.0f, 0.0f}, 0.0f, desc), 0u);
        return body;
    }

    Body2DHandle_t addStaticPolygon(std::span<const glm::vec2> points) const {
        const Body2DHandle_t body = world->createBody({});
        EXPECT_NE(world->addPolygon(body, points, 0.0f, {}), 0u);
        return body;
    }

    // Platformer loop: gravity in the velocity, vertical speed dropped on landing, one world step per move.
    Character2DResult_t walk(Character2DHandle_t character, float vx, float& vy, float seconds, float* peakY = nullptr) const {
        Character2DResult_t result;
        for (int i = 0; i < stepsFor(seconds); ++i) {
            vy -= kGravity * kDt;
            result = world->moveCharacter(character, {vx, vy}, kDt);
            vy = result.onGround ? 0.0f : result.velocity.y;
            world->step(kDt);
            if (peakY != nullptr) {
                *peakY = std::max(*peakY, result.position.y);
            }
        }
        return result;
    }

    // A pendulum released horizontally: over one full period (about 3.4 s for 3 m) it passes the bottom and
    // stays at the same distance from the pivot at every step.
    void expectSwingsAtRadius(Body2DHandle_t bob, const glm::vec2& pivot, float radius) const {
        float lowest = world->position(bob).y;
        float worstError = 0.0f;
        for (int i = 0; i < stepsFor(3.5f); ++i) {
            world->step(kDt);
            lowest = std::min(lowest, world->position(bob).y);
            worstError = std::max(worstError, std::abs(glm::length(world->position(bob) - pivot) - radius));
        }
        EXPECT_LT(lowest, pivot.y - radius + 0.1f);  // it swung through the bottom
        EXPECT_LT(worstError, 0.05f);
    }

    IPhysics2D* world = nullptr;
};

// ---------------------------------------------------------------------------------------------------------------------
// bodies and shapes

TEST_F(Physics2D, BoxFallsAndRestsOnGround) {
    addGround();
    const Body2DHandle_t box = world->createBody({.type = EBody2DType::kDynamic, .position = {0.0f, 5.0f}, .userData = 42});
    ASSERT_NE(world->addBox(box, {0.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, {}), 0u);
    EXPECT_EQ(world->bodyUserData(box), 42u);
    EXPECT_NEAR(world->mass(box), 1.0f, 1e-4f);  // 1 m^2 at density 1

    run(3.0f);
    EXPECT_NEAR(world->position(box).y, 0.5f, 0.02f);
    EXPECT_NEAR(world->position(box).x, 0.0f, 0.01f);
    EXPECT_NEAR(world->angle(box), 0.0f, 0.01f);
    EXPECT_LT(glm::length(world->linearVelocity(box)), 0.05f);
}

TEST_F(Physics2D, RestitutionBounces) {
    addGround();
    auto ball = [&](float x, float restitution) {
        const Body2DHandle_t body = world->createBody({.type = EBody2DType::kDynamic, .position = {x, 5.0f}});
        EXPECT_NE(world->addCircle(body, {0.0f, 0.0f}, 0.5f, {.restitution = restitution}), 0u);
        return body;
    };
    const Body2DHandle_t bouncy = ball(-3.0f, 0.8f);
    const Body2DHandle_t dead = ball(3.0f, 0.0f);

    // Highest point after first touching the ground.
    float bouncyPeak = 0.0f;
    float deadPeak = 0.0f;
    bool bouncyLanded = false;
    bool deadLanded = false;
    for (int i = 0; i < stepsFor(2.0f); ++i) {
        world->step(kDt);
        const float bouncyY = world->position(bouncy).y;
        const float deadY = world->position(dead).y;
        bouncyLanded = bouncyLanded || bouncyY < 0.7f;
        deadLanded = deadLanded || deadY < 0.7f;
        if (bouncyLanded) bouncyPeak = std::max(bouncyPeak, bouncyY);
        if (deadLanded) deadPeak = std::max(deadPeak, deadY);
    }
    EXPECT_TRUE(bouncyLanded);
    EXPECT_TRUE(deadLanded);
    EXPECT_GT(bouncyPeak, 2.5f);  // 0.8^2 of a 4.5 m drop is about 2.9 m
    EXPECT_LT(deadPeak, 0.7f);
}

TEST_F(Physics2D, LayersFilterCollisions) {
    addGround(0.0f, {.layer = 1});
    const Body2DHandle_t onGround = addDynamicBox({-2.0f, 2.0f}, {.layer = 2, .mask = 1});
    const Body2DHandle_t ghost = addDynamicBox({2.0f, 2.0f}, {.layer = 4, .mask = 4});
    run(2.0f);
    EXPECT_NEAR(world->position(onGround).y, 0.5f, 0.02f);
    EXPECT_LT(world->position(ghost).y, -5.0f);  // fell through
}

TEST_F(Physics2D, LayersFilterQueries) {
    const Body2DHandle_t ground = addGround(0.0f, {.layer = 1});
    const Body2DHandle_t crate = addStaticBox({10.0f, 2.0f}, {0.5f, 0.5f}, {.layer = 8});

    const Ray2DHit_t throughCrate = world->rayCast({10.0f, 5.0f}, {0.0f, -10.0f}, 1);
    ASSERT_TRUE(throughCrate.hit);
    EXPECT_EQ(throughCrate.body, ground);
    EXPECT_NEAR(throughCrate.point.y, 0.0f, 1e-3f);

    const Ray2DHit_t onCrate = world->rayCast({10.0f, 5.0f}, {0.0f, -10.0f}, 8);
    ASSERT_TRUE(onCrate.hit);
    EXPECT_EQ(onCrate.body, crate);
    EXPECT_NEAR(onCrate.point.y, 2.5f, 1e-3f);

    EXPECT_FALSE(world->rayCast({10.0f, 5.0f}, {0.0f, -10.0f}, 16).hit);

    std::vector<Shape2DRef_t> found;
    world->overlapPoint({10.0f, 2.0f}, 1, found);
    EXPECT_TRUE(found.empty());
    world->overlapPoint({10.0f, 2.0f}, 8, found);
    EXPECT_EQ(found.size(), 1u);
}

TEST_F(Physics2D, SensorsReportWithoutPushing) {
    addGround();
    const Body2DHandle_t zone = world->createBody({.position = {0.0f, 3.0f}});
    const Shape2DHandle_t sensor = world->addBox(zone, {2.0f, 0.5f}, {0.0f, 0.0f}, 0.0f, {.sensor = true});
    ASSERT_NE(sensor, 0u);
    const Body2DHandle_t box = addDynamicBox({0.0f, 6.0f});

    run(3.0f);
    EXPECT_NEAR(world->position(box).y, 0.5f, 0.02f);  // fell straight through the sensor

    Physics2DEvents_t events;
    world->takeEvents(events);
    ASSERT_EQ(events.sensorBegins.size(), 1u);
    ASSERT_EQ(events.sensorEnds.size(), 1u);
    EXPECT_EQ(events.sensorBegins[0].sensor, sensor);
    EXPECT_EQ(events.sensorBegins[0].visitorBody, box);
    EXPECT_EQ(events.sensorEnds[0].visitorBody, box);
    for (const ContactBegin2D_t& contact : events.contactBegins) {
        EXPECT_NE(contact.shapeA, sensor);
        EXPECT_NE(contact.shapeB, sensor);
    }

    // Queries never return sensors.
    std::vector<Shape2DRef_t> found;
    world->overlapPoint({0.0f, 3.0f}, kPhysics2DAllLayers, found);
    EXPECT_TRUE(found.empty());
    EXPECT_FALSE(world->rayCast({0.0f, 4.0f}, {0.0f, -1.5f}, kPhysics2DAllLayers).hit);
}

// ---------------------------------------------------------------------------------------------------------------------
// queries

TEST_F(Physics2D, RayCastFindsTheClosestAndAllHits) {
    const Body2DHandle_t ground = addGround();
    const Body2DHandle_t near = addStaticBox({3.0f, 1.0f}, {1.0f, 1.0f});
    const Body2DHandle_t far = addStaticBox({8.0f, 1.0f}, {1.0f, 1.0f});

    const Ray2DHit_t down = world->rayCast({0.0f, 5.0f}, {0.0f, -10.0f}, kPhysics2DAllLayers);
    ASSERT_TRUE(down.hit);
    EXPECT_EQ(down.body, ground);
    EXPECT_NEAR(down.point.y, 0.0f, 1e-3f);
    EXPECT_NEAR(down.normal.y, 1.0f, 1e-3f);
    EXPECT_NEAR(down.fraction, 0.5f, 1e-3f);
    EXPECT_EQ(world->shapeBody(down.shape), ground);

    EXPECT_FALSE(world->rayCast({0.0f, 5.0f}, {0.0f, 3.0f}, kPhysics2DAllLayers).hit);

    const Ray2DHit_t sideways = world->rayCast({-5.0f, 1.0f}, {20.0f, 0.0f}, kPhysics2DAllLayers);
    ASSERT_TRUE(sideways.hit);
    EXPECT_EQ(sideways.body, near);
    EXPECT_NEAR(sideways.point.x, 2.0f, 1e-3f);

    std::vector<Ray2DHit_t> hits;
    world->rayCastAll({-5.0f, 1.0f}, {20.0f, 0.0f}, kPhysics2DAllLayers, hits);
    ASSERT_EQ(hits.size(), 2u);
    EXPECT_EQ(hits[0].body, near);
    EXPECT_EQ(hits[1].body, far);
    EXPECT_NEAR(hits[1].point.x, 7.0f, 1e-3f);
    EXPECT_LT(hits[0].fraction, hits[1].fraction);
}

TEST_F(Physics2D, ShapeCastStopsAtTheFirstSurface) {
    const Body2DHandle_t ground = addGround();
    const std::array<glm::vec2, 1> circle{glm::vec2{0.0f, 5.0f}};
    const Ray2DHit_t hit = world->shapeCast(circle, 0.5f, {0.0f, -10.0f}, kPhysics2DAllLayers);
    ASSERT_TRUE(hit.hit);
    EXPECT_EQ(hit.body, ground);
    EXPECT_NEAR(hit.fraction, 0.45f, 0.01f);  // the circle's bottom reaches y = 0 after 4.5 m
    EXPECT_NEAR(hit.point.y, 0.0f, 0.01f);
    EXPECT_NEAR(hit.normal.y, 1.0f, 1e-3f);

    // A box swept sideways into a wall.
    addStaticBox({5.0f, 2.0f}, {0.5f, 2.0f});
    const std::array<glm::vec2, 4> box{glm::vec2{-0.5f, 1.0f}, glm::vec2{0.5f, 1.0f}, glm::vec2{0.5f, 2.0f}, glm::vec2{-0.5f, 2.0f}};
    const Ray2DHit_t wall = world->shapeCast(box, 0.0f, {10.0f, 0.0f}, kPhysics2DAllLayers);
    ASSERT_TRUE(wall.hit);
    EXPECT_NEAR(wall.fraction, 0.4f, 0.01f);  // the right face at 0.5 meets the wall at 4.5
    EXPECT_NEAR(wall.normal.x, -1.0f, 1e-3f);
}

TEST_F(Physics2D, OverlapsFindTouchingShapes) {
    const Body2DHandle_t ground = addGround();
    const Body2DHandle_t crate = addStaticBox({3.0f, 1.0f}, {1.0f, 1.0f});
    std::vector<Shape2DRef_t> found;

    world->overlapPoint({3.0f, 1.0f}, kPhysics2DAllLayers, found);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].body, crate);
    world->overlapPoint({0.0f, -0.25f}, kPhysics2DAllLayers, found);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].body, ground);
    world->overlapPoint({0.0f, 5.0f}, kPhysics2DAllLayers, found);
    EXPECT_TRUE(found.empty());

    world->overlapBox({1.5f, 1.0f}, {0.6f, 0.25f}, 0.0f, kPhysics2DAllLayers, found);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].body, crate);
    world->overlapBox({0.0f, 0.0f}, {5.0f, 0.5f}, 0.0f, kPhysics2DAllLayers, found);
    EXPECT_EQ(found.size(), 2u);
    EXPECT_LT(found[0].shape, found[1].shape);  // sorted

    world->overlapCircle({3.0f, 3.0f}, 0.5f, kPhysics2DAllLayers, found);
    EXPECT_TRUE(found.empty());
    world->overlapCircle({3.0f, 3.0f}, 1.5f, kPhysics2DAllLayers, found);
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(found[0].body, crate);
}

// ---------------------------------------------------------------------------------------------------------------------
// joints

TEST_F(Physics2D, RevoluteJointKeepsTheRadius) {
    const Body2DHandle_t pivot = world->createBody({.position = {0.0f, 10.0f}});
    const Body2DHandle_t bob = addDynamicBox({3.0f, 10.0f});
    ASSERT_NE(world->createJoint({.type = EJoint2DType::kRevolute, .bodyA = pivot, .bodyB = bob, .anchorA = {0.0f, 10.0f}}), 0u);
    expectSwingsAtRadius(bob, {0.0f, 10.0f}, 3.0f);
}

TEST_F(Physics2D, PrismaticJointKeepsTheAxis) {
    const Body2DHandle_t rail = world->createBody({.position = {0.0f, 10.0f}});
    const Body2DHandle_t slider = addDynamicBox({2.0f, 10.0f});
    ASSERT_NE(world->createJoint({.type = EJoint2DType::kPrismatic, .bodyA = rail, .bodyB = slider, .anchorA = {2.0f, 10.0f},
                                  .axis = {1.0f, 0.0f}}),
              0u);
    world->setLinearVelocity(slider, {3.0f, 3.0f});
    run(1.0f);
    EXPECT_GT(world->position(slider).x, 3.0f);  // moves along the axis
    EXPECT_NEAR(world->position(slider).y, 10.0f, 0.02f);  // not across it, despite gravity
    EXPECT_NEAR(world->angle(slider), 0.0f, 0.01f);
}

TEST_F(Physics2D, DistanceJointKeepsTheLength) {
    const Body2DHandle_t hook = world->createBody({.position = {0.0f, 10.0f}});
    const Body2DHandle_t weight = addDynamicBox({3.0f, 10.0f});
    ASSERT_NE(world->createJoint({.type = EJoint2DType::kDistance, .bodyA = hook, .bodyB = weight, .anchorA = {0.0f, 10.0f},
                                  .anchorB = {3.0f, 10.0f}}),
              0u);
    expectSwingsAtRadius(weight, {0.0f, 10.0f}, 3.0f);
}

TEST_F(Physics2D, WeldJointHoldsThePose) {
    const Body2DHandle_t wall = world->createBody({.position = {0.0f, 10.0f}});
    const Body2DHandle_t shelf = addDynamicBox({1.0f, 10.0f});
    ASSERT_NE(world->createJoint({.type = EJoint2DType::kWeld, .bodyA = wall, .bodyB = shelf, .anchorA = {0.5f, 10.0f}}), 0u);
    run(2.0f);
    EXPECT_NEAR(world->position(shelf).x, 1.0f, 0.05f);
    EXPECT_NEAR(world->position(shelf).y, 10.0f, 0.05f);
    EXPECT_NEAR(world->angle(shelf), 0.0f, 0.05f);
}

TEST_F(Physics2D, WheelJointMovesOnlyAlongItsAxis) {
    const Body2DHandle_t chassis = world->createBody({.position = {0.0f, 10.0f}});
    const Body2DHandle_t wheel = world->createBody({.type = EBody2DType::kDynamic, .position = {0.0f, 8.0f}});
    ASSERT_NE(world->addCircle(wheel, {0.0f, 0.0f}, 0.5f, {}), 0u);
    ASSERT_NE(world->createJoint({.type = EJoint2DType::kWheel, .bodyA = chassis, .bodyB = wheel, .anchorA = {0.0f, 8.0f},
                                  .axis = {0.0f, 1.0f}, .enableSpring = true, .hertz = 4.0f, .dampingRatio = 0.7f}),
              0u);
    world->setLinearVelocity(wheel, {5.0f, 0.0f});
    run(1.0f);
    EXPECT_NEAR(world->position(wheel).x, 0.0f, 0.02f);
    EXPECT_LT(world->position(wheel).y, 8.0f);  // the suspension gives under gravity
    EXPECT_GT(world->position(wheel).y, 7.0f);
}

TEST_F(Physics2D, MouseJointDragsTowardTheTarget) {
    const Body2DHandle_t box = addDynamicBox({0.0f, 5.0f});
    const Joint2DHandle_t mouse = world->createJoint({.type = EJoint2DType::kMouse, .bodyB = box, .anchorA = {0.0f, 5.0f}});
    ASSERT_NE(mouse, 0u);
    EXPECT_TRUE(world->setMouseTarget(mouse, {3.0f, 6.0f}));
    run(2.0f);
    EXPECT_NEAR(world->position(box).x, 3.0f, 0.1f);
    EXPECT_NEAR(world->position(box).y, 6.0f, 0.1f);
    EXPECT_FALSE(world->setMotorSpeed(mouse, 1.0f));  // a mouse joint has no motor
}

// ---------------------------------------------------------------------------------------------------------------------
// character mover

TEST_F(Physics2D, MoverClimbsAWalkableSlope) {
    addGround();
    // 30 degree ramp from x = 4 to 9, then flat on top up to x = 14.
    const float top = 5.0f * std::tan(std::numbers::pi_v<float> / 6.0f);
    const std::array<glm::vec2, 4> hill{glm::vec2{4.0f, 0.0f}, glm::vec2{14.0f, 0.0f}, glm::vec2{14.0f, top}, glm::vec2{9.0f, top}};
    addStaticPolygon(hill);
    const Character2DHandle_t character = world->createCharacter({.position = {0.0f, 0.01f}});
    ASSERT_NE(character, 0u);

    float vy = 0.0f;
    const Character2DResult_t onSlope = walk(character, 4.0f, vy, 1.8f);
    EXPECT_GT(onSlope.position.y, 0.3f);
    EXPECT_LT(onSlope.position.y, top);
    EXPECT_TRUE(onSlope.onGround);
    EXPECT_GT(onSlope.groundNormal.x, -0.6f);
    EXPECT_LT(onSlope.groundNormal.x, -0.4f);  // sin 30

    const Character2DResult_t onTop = walk(character, 4.0f, vy, 1.7f);
    EXPECT_GT(onTop.position.x, 10.0f);
    EXPECT_NEAR(onTop.position.y, top, 0.03f);
    EXPECT_TRUE(onTop.onGround);
}

TEST_F(Physics2D, MoverStopsAtAWall) {
    const Body2DHandle_t ground = addGround();
    addStaticBox({3.0f, 1.5f}, {0.5f, 1.5f});  // face at x = 2.5
    const Character2DHandle_t character = world->createCharacter({.position = {0.0f, 0.01f}, .radius = 0.3f});
    float vy = 0.0f;
    const Character2DResult_t result = walk(character, 4.0f, vy, 2.0f);
    EXPECT_NEAR(result.position.x, 2.5f - 0.3f, 0.03f);
    EXPECT_NEAR(result.position.y, 0.0f, 0.02f);
    EXPECT_TRUE(result.hitWall);
    EXPECT_TRUE(result.onGround);
    EXPECT_EQ(result.groundBody, ground);
    EXPECT_NEAR(result.velocity.x, 0.0f, 0.01f);  // the part into the wall is removed
}

TEST_F(Physics2D, MoverStopsAtATooSteepSlope) {
    addGround();
    // 60 degree slope starting at x = 3; the mover's max slope is 45 degrees.
    const std::array<glm::vec2, 3> cliff{glm::vec2{3.0f, 0.0f}, glm::vec2{8.0f, 0.0f}, glm::vec2{8.0f, 5.0f * std::sqrt(3.0f)}};
    addStaticPolygon(cliff);
    const Character2DHandle_t character = world->createCharacter({.position = {0.0f, 0.01f}});
    float vy = 0.0f;
    const Character2DResult_t result = walk(character, 4.0f, vy, 2.0f);
    EXPECT_LT(result.position.x, 3.0f);
    EXPECT_LT(result.position.y, 0.05f);  // did not climb
    EXPECT_TRUE(result.hitWall);
    EXPECT_TRUE(result.onGround);
}

TEST_F(Physics2D, MoverPassesUpThroughAOneWayPlatformAndLandsOnIt) {
    addGround();
    const Body2DHandle_t platform = addStaticBox({0.0f, 1.95f}, {2.0f, 0.05f}, {.oneWay = true});  // top at y = 2
    const Character2DHandle_t character = world->createCharacter({.position = {0.0f, 0.01f}, .height = 1.0f});
    float vy = 0.0f;
    std::ignore = walk(character, 0.0f, vy, 0.2f);

    vy = 11.0f;  // jumps about 3 m
    float peak = 0.0f;
    const Character2DResult_t result = walk(character, 0.0f, vy, 2.0f, &peak);
    EXPECT_GT(peak, 2.5f);  // went up through the platform
    EXPECT_NEAR(result.position.y, 2.0f, 0.03f);  // and landed on it
    EXPECT_TRUE(result.onGround);
    EXPECT_EQ(result.groundBody, platform);
}

TEST_F(Physics2D, OneWayPlatformLetsBodiesUpAndHoldsThemOnTop) {
    addStaticBox({0.0f, 1.95f}, {2.0f, 0.05f}, {.oneWay = true});  // top at y = 2
    const Body2DHandle_t ball = world->createBody({.type = EBody2DType::kDynamic, .position = {0.0f, 0.0f}});
    ASSERT_NE(world->addCircle(ball, {0.0f, 0.0f}, 0.25f, {}), 0u);
    world->setLinearVelocity(ball, {0.0f, 10.0f});  // rises about 5 m
    run(3.0f);
    EXPECT_NEAR(world->position(ball).y, 2.25f, 0.03f);  // resting on the top
}

// ---------------------------------------------------------------------------------------------------------------------
// tilemap colliders

TEST_F(Physics2D, TileCollidersHaveNoSeams) {
    std::vector<uint8_t> solid(40, 1);
    const Body2DHandle_t floor =
        world->addTileColliders({.width = 40, .height = 1, .tileSize = {1.0f, 1.0f}, .origin = {-20.0f, -1.0f}, .solid = solid, .friction = 0.0f});
    ASSERT_NE(floor, 0u);
    EXPECT_EQ(world->stats().shapes, 4u);  // 40 tiles merged into one outline of four segments

    // A frictionless box slides over 24 tile borders without catching.
    const Body2DHandle_t box = addDynamicBox({-15.0f, 0.5f}, {.friction = 0.0f});
    run(0.25f);  // settle
    world->setLinearVelocity(box, {8.0f, 0.0f});
    run(3.0f);
    EXPECT_NEAR(world->position(box).x, -15.0f + 24.0f, 0.3f);
    EXPECT_NEAR(world->position(box).y, 0.5f, 0.02f);
    EXPECT_NEAR(world->angle(box), 0.0f, 0.01f);
    EXPECT_GT(world->linearVelocity(box).x, 7.9f);

    // The mover walks across the same borders.
    const Character2DHandle_t character = world->createCharacter({.position = {-18.0f, 0.01f}});
    float vy = 0.0f;
    const Character2DResult_t walked = walk(character, 4.0f, vy, 2.0f);
    EXPECT_NEAR(walked.position.x, -18.0f + 8.0f, 0.1f);
    EXPECT_NEAR(walked.position.y, 0.0f, 0.02f);
    EXPECT_FALSE(walked.hitWall);
}

TEST_F(Physics2D, TileCollidersTraceHolesAndCorners) {
    // A ring of eight cells around a hole: an outer and an inner outline, four segments each.
    const std::vector<uint8_t> ring{1, 1, 1, 1, 0, 1, 1, 1, 1};
    ASSERT_NE(world->addTileColliders({.width = 3, .height = 3, .solid = ring}), 0u);
    EXPECT_EQ(world->stats().shapes, 8u);

    // Two cells touching only at a corner stay two outlines.
    const std::vector<uint8_t> diagonal{1, 0, 0, 1};
    ASSERT_NE(world->addTileColliders({.width = 2, .height = 2, .origin = {10.0f, 0.0f}, .solid = diagonal}), 0u);
    EXPECT_EQ(world->stats().shapes, 16u);

    // A ball dropped into the hole stays inside it.
    const Body2DHandle_t ball = world->createBody({.type = EBody2DType::kDynamic, .position = {1.5f, 1.5f}});
    ASSERT_NE(world->addCircle(ball, {0.0f, 0.0f}, 0.3f, {}), 0u);
    run(1.0f);
    EXPECT_NEAR(world->position(ball).y, 1.3f, 0.02f);

    EXPECT_EQ(world->addTileColliders({.width = 3, .height = 3, .solid = diagonal}), 0u);  // wrong size
    EXPECT_EQ(world->addTileColliders({}), 0u);
}

// ---------------------------------------------------------------------------------------------------------------------
// events, handles, worlds

TEST_F(Physics2D, ContactEventsBeginAndEndOnce) {
    const Body2DHandle_t ground = addGround();
    const Body2DHandle_t box = addDynamicBox({0.0f, 3.0f});
    run(2.0f);

    Physics2DEvents_t events;
    world->takeEvents(events);
    const auto begins = std::ranges::count_if(events.contactBegins, [&](const ContactBegin2D_t& e) {
        return samePair(e.bodyA, e.bodyB, ground, box);
    });
    EXPECT_EQ(begins, 1);
    EXPECT_TRUE(events.contactEnds.empty());
    ASSERT_FALSE(events.hits.empty());
    EXPECT_TRUE(samePair(events.hits[0].bodyA, events.hits[0].bodyB, ground, box));
    EXPECT_GT(events.hits[0].approachSpeed, 5.0f);  // fell 2.5 m
    EXPECT_GT(events.hits[0].impulse, 0.0f);

    // Taken events are gone.
    world->takeEvents(events);
    EXPECT_TRUE(events.contactBegins.empty());
    EXPECT_TRUE(events.hits.empty());

    world->setTransform(box, {0.0f, 10.0f}, 0.0f);
    run(0.1f);
    world->takeEvents(events);
    EXPECT_TRUE(events.contactBegins.empty());
    ASSERT_EQ(events.contactEnds.size(), 1u);
    EXPECT_TRUE(samePair(events.contactEnds[0].bodyA, events.contactEnds[0].bodyB, ground, box));
}

TEST_F(Physics2D, StaleHandlesAreRefused) {
    const Body2DHandle_t body = addDynamicBox({0.0f, 0.0f});
    const Shape2DHandle_t extra = world->addCircle(body, {0.0f, 1.0f}, 0.2f, {});
    ASSERT_NE(extra, 0u);
    EXPECT_TRUE(world->removeShape(extra));
    EXPECT_FALSE(world->removeShape(extra));
    EXPECT_FALSE(world->isShape(extra));

    const Body2DHandle_t anchor = world->createBody({});
    const Joint2DHandle_t joint = world->createJoint({.bodyA = anchor, .bodyB = body});
    ASSERT_NE(joint, 0u);
    EXPECT_TRUE(world->destroyJoint(joint));
    EXPECT_FALSE(world->destroyJoint(joint));

    EXPECT_TRUE(world->destroyBody(body));
    EXPECT_FALSE(world->isBody(body));
    EXPECT_FALSE(world->destroyBody(body));
    EXPECT_FALSE(world->setLinearVelocity(body, {1.0f, 0.0f}));
    EXPECT_EQ(world->position(body), glm::vec2{0.0f});
    EXPECT_EQ(world->addBox(body, {0.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, {}), 0u);
    const Body2DHandle_t reused = world->createBody({});
    EXPECT_NE(reused, body);  // same slot, new generation
    EXPECT_FALSE(world->isBody(body));

    const Character2DHandle_t character = world->createCharacter({});
    ASSERT_NE(character, 0u);
    EXPECT_FALSE(world->destroyBody(world->characterBody(character)));  // owned by the character
    EXPECT_TRUE(world->destroyCharacter(character));
    EXPECT_FALSE(world->destroyCharacter(character));
    EXPECT_FALSE(world->setCharacterPosition(character, {1.0f, 1.0f}));
    const Character2DHandle_t next = world->createCharacter({});
    EXPECT_NE(next, character);
    EXPECT_FALSE(world->destroyCharacter(character));

    EXPECT_FALSE(world->isBody(0));
    EXPECT_FALSE(world->destroyBody(0));
    EXPECT_EQ(world->createJoint({.bodyA = 0, .bodyB = anchor}), 0u);
}

TEST_F(Physics2D, TwoWorldsAreIndependent) {
    IPhysics2D* other = factory()->createWorld({});
    ASSERT_NE(other, nullptr);
    ASSERT_NE(other, world);

    addGround();
    const Body2DHandle_t box = addDynamicBox({0.0f, 5.0f});
    const Body2DHandle_t otherBox = other->createBody({.type = EBody2DType::kDynamic, .position = {0.0f, 5.0f}, .gravityScale = 0.0f});
    ASSERT_NE(other->addBox(otherBox, {0.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, {}), 0u);

    run(1.0f);
    EXPECT_LT(world->position(box).y, 4.0f);
    EXPECT_EQ(other->position(otherBox), glm::vec2(0.0f, 5.0f));  // never stepped
    EXPECT_FALSE(other->rayCast({0.0f, 2.0f}, {0.0f, -5.0f}, kPhysics2DAllLayers).hit);  // no ground there
    EXPECT_FALSE(other->isBody(box));  // a handle of another world is refused
    EXPECT_FALSE(world->isBody(otherBox));
    EXPECT_EQ(other->stats().bodies, 1u);
    factory()->destroyWorld(other);
}

// Same inputs, same fixed steps: bit-identical results.
TEST_F(Physics2D, FixedStepRunIsDeterministic) {
    auto simulate = [](IPhysics2D* target) {
        const Body2DHandle_t ground = target->createBody({.position = {0.0f, -0.5f}});
        std::ignore = target->addBox(ground, {50.0f, 0.5f}, {0.0f, 0.0f}, 0.0f, {});
        std::vector<Body2DHandle_t> bodies;
        for (int i = 0; i < 20; ++i) {
            const glm::vec2 position{0.37f * static_cast<float>(i % 5), 1.0f + 1.1f * static_cast<float>(i)};
            const Body2DHandle_t body =
                target->createBody({.type = EBody2DType::kDynamic, .position = position, .angle = 0.1f * static_cast<float>(i)});
            if (i % 2 == 0) {
                std::ignore = target->addBox(body, {0.4f, 0.3f}, {0.0f, 0.0f}, 0.0f, {});
            } else {
                std::ignore = target->addCircle(body, {0.0f, 0.0f}, 0.35f, {.restitution = 0.3f});
            }
            bodies.push_back(body);
        }
        for (int i = 0; i < 180; ++i) {
            target->step(kDt);
        }
        std::vector<float> state;
        for (const Body2DHandle_t body : bodies) {
            state.push_back(target->position(body).x);
            state.push_back(target->position(body).y);
            state.push_back(target->angle(body));
        }
        return state;
    };
    IPhysics2D* other = factory()->createWorld({});
    ASSERT_NE(other, nullptr);
    const std::vector<float> first = simulate(world);
    const std::vector<float> second = simulate(other);
    EXPECT_EQ(first, second);
    factory()->destroyWorld(other);
}

// ---------------------------------------------------------------------------------------------------------------------
// variables, debug draw, stats

TEST(Physics2DVars, VariablesDriveGravity) {
    auto* varSets = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(varSets, nullptr);
    IVars* vars = varSets->createVars();
    ASSERT_NE(factory(), nullptr);
    IPhysics2D* world = factory()->createWorld({.vars = vars});
    for (const char* name : {"phys2d_gravity_x", "phys2d_gravity_y", "phys2d_substeps", "phys2d_hit_speed", "phys2d_restitution_speed",
                             "phys2d_sleep", "phys2d_continuous"}) {
        EXPECT_TRUE(vars->defined(name)) << name;
    }
    EXPECT_FLOAT_EQ(vars->getFloat("phys2d_gravity_y"), -10.0f);

    const Body2DHandle_t box = world->createBody({.type = EBody2DType::kDynamic, .position = {0.0f, 5.0f}});
    ASSERT_NE(world->addBox(box, {0.5f, 0.5f}, {0.0f, 0.0f}, 0.0f, {}), 0u);
    std::ignore = vars->execute("phys2d_gravity_y 0; phys2d_gravity_x 5");
    vars->commit();
    for (int i = 0; i < stepsFor(1.0f); ++i) {
        world->step(kDt);
    }
    EXPECT_NEAR(world->position(box).y, 5.0f, 1e-4f);
    EXPECT_NEAR(world->position(box).x, 2.5f, 0.1f);  // x = 5 / 2 * t^2

    EXPECT_FALSE(vars->set("phys2d_substeps", 100).has_value());  // out of range
    factory()->destroyWorld(world);
}

TEST_F(Physics2D, DebugDrawGivesLines) {
    addGround();
    const Body2DHandle_t box = addDynamicBox({0.0f, 2.0f});
    const Body2DHandle_t ball = world->createBody({.type = EBody2DType::kDynamic, .position = {2.0f, 2.0f}});
    ASSERT_NE(world->addCircle(ball, {0.0f, 0.0f}, 0.5f, {}), 0u);
    ASSERT_NE(world->createJoint({.type = EJoint2DType::kDistance, .bodyA = box, .bodyB = ball, .anchorA = {0.0f, 2.0f},
                                  .anchorB = {2.0f, 2.0f}}),
              0u);

    std::vector<DebugLine2D_t> lines;
    world->debugDraw({}, lines);
    EXPECT_GE(lines.size(), 4u + 4u + 16u);  // two boxes, a circle, the joint
    for (const DebugLine2D_t& line : lines) {
        EXPECT_TRUE(std::isfinite(line.a.x) && std::isfinite(line.b.y));
    }

    world->debugDraw({.shapes = false, .joints = false}, lines);
    EXPECT_TRUE(lines.empty());
}

TEST_F(Physics2D, StatsCountTheWorld) {
    addGround();
    const Body2DHandle_t box = addDynamicBox({0.0f, 2.0f});
    const Body2DHandle_t anchor = world->createBody({.position = {0.0f, 5.0f}});
    ASSERT_NE(world->createJoint({.bodyA = anchor, .bodyB = box, .anchorA = {0.0f, 2.0f}}), 0u);
    ASSERT_NE(world->createCharacter({.position = {5.0f, 0.0f}}), 0u);
    run(0.5f);

    const Physics2DStats_t stats = world->stats();
    EXPECT_EQ(stats.bodies, 4u);  // ground, box, anchor, the character's body
    EXPECT_EQ(stats.shapes, 3u);
    EXPECT_EQ(stats.joints, 1u);
    EXPECT_EQ(stats.characters, 1u);
    EXPECT_EQ(stats.steps, static_cast<uint64_t>(stepsFor(0.5f)));
    EXPECT_GE(stats.lastStepMs, 0.0);
}

TEST_F(Physics2D, BadGeometryIsRefused) {
    const Body2DHandle_t body = world->createBody({});
    const std::array<glm::vec2, 3> line{glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 0.0f}, glm::vec2{2.0f, 0.0f}};
    EXPECT_EQ(world->addPolygon(body, line, 0.0f, {}), 0u);  // collinear: no hull
    EXPECT_EQ(world->addBox(body, {0.0f, 1.0f}, {0.0f, 0.0f}, 0.0f, {}), 0u);
    EXPECT_EQ(world->addCircle(body, {0.0f, 0.0f}, 0.0f, {}), 0u);
    EXPECT_EQ(world->addSegment(body, {1.0f, 1.0f}, {1.0f, 1.0f}, {}), 0u);
    const std::array<glm::vec2, 3> shortChain{glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 0.0f}, glm::vec2{2.0f, 0.0f}};
    EXPECT_EQ(world->addChain(body, {.points = shortChain}), 0u);  // needs four points
    EXPECT_EQ(world->createCharacter({.radius = 0.5f, .height = 0.5f}), 0u);  // shorter than its width

    const std::array<glm::vec2, 4> square{glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 0.0f}, glm::vec2{1.0f, 1.0f}, glm::vec2{0.0f, 1.0f}};
    const Chain2DHandle_t chain = world->addChain(body, {.points = square, .loop = true});
    ASSERT_NE(chain, 0u);
    EXPECT_TRUE(world->removeChain(chain));
    EXPECT_FALSE(world->removeChain(chain));
}

}  // namespace
