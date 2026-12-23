#include "engine/interface/i_physics.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <tuple>
#include <vector>

#include <glm/geometric.hpp>
#include <gtest/gtest.h>

namespace {

using namespace zigzag;

constexpr float kDt = 1.0f / 64.0f;
constexpr glm::vec3 kFall{0.0f, -5.0f, 0.0f};
constexpr float kRadius = CharacterDesc_t{}.radius;

IPhysicsFactory* factory() { return e2e::interfaceOf<IPhysicsFactory>("physics", kPhysicsFactoryInterface); }

BodyDesc_t staticBox(const glm::vec3& center, const glm::vec3& halfExtents) {
    return {.halfExtents = halfExtents, .position = center};
}

BodyDesc_t dynamicBox(const glm::vec3& center) { return {.type = EBodyType::kDynamic, .position = center}; }

// Ground (top at y=0) and a wall whose near face is at z=-3.
void buildMap(IPhysics& physics) {
    const std::array map{staticBox({0.0f, -0.5f, 0.0f}, {30.0f, 0.5f, 30.0f}), staticBox({0.0f, 1.5f, -3.5f}, {5.0f, 1.5f, 0.5f})};
    std::array<BodyHandle_t, 2> bodies{};
    physics.createBodies(map, bodies);
    ASSERT_NE(bodies[0], 0u);
    ASSERT_NE(bodies[1], 0u);
}

BodyState_t stateOf(const IPhysics& physics, BodyHandle_t body) {
    BodyState_t state;
    physics.readStates({&body, 1}, {&state, 1});
    return state;
}

CharacterState_t stateOfCharacter(const IPhysics& physics, CharacterHandle_t character) {
    CharacterState_t state;
    physics.readCharacters({&character, 1}, {&state, 1});
    return state;
}

bool resize(IPhysics& physics, const CharacterSize_t& size) {
    bool accepted = false;
    physics.resizeCharacters({&size, 1}, {&accepted, 1});
    return accepted;
}

void steps(IPhysics& physics, int count) {
    for (int i = 0; i < count; ++i) {
        physics.step(kDt);
    }
}

// Bitwise for every number (no NaN is expected).
void expectSame(const BodyState_t& a, const BodyState_t& b) {
    EXPECT_EQ(a.body, b.body);
    EXPECT_EQ(a.position, b.position);
    EXPECT_EQ(a.rotation, b.rotation);
    EXPECT_EQ(a.linearVelocity, b.linearVelocity);
    EXPECT_EQ(a.angularVelocity, b.angularVelocity);
    EXPECT_EQ(a.awake, b.awake);
}

// A fresh world with the map per test.
class Physics : public testing::Test {
protected:
    void SetUp() override {
        ASSERT_NE(factory(), nullptr);
        physics = factory()->createWorld({});
        ASSERT_NE(physics, nullptr);
        buildMap(*physics);
    }

    void TearDown() override {
        if (physics != nullptr) {
            factory()->destroyWorld(physics);
        }
    }

    // Moves with the same velocity for `seconds` and returns the last result.
    CharacterResult_t move(CharacterHandle_t character, const glm::vec3& velocity, float seconds) const {
        CharacterResult_t result;
        for (int i = 0; i < static_cast<int>(seconds / kDt); ++i) {
            result = physics->moveCharacter(character, velocity, kDt);
        }
        return result;
    }

    IPhysics* physics = nullptr;
};

// ---- worlds ----

TEST_F(Physics, FactoryGivesEachUserItsOwnWorld) {
    IPhysics* other = factory()->createWorld({});
    ASSERT_NE(other, nullptr);
    EXPECT_NE(other, physics);
    // The other world is empty: the ray that hits our ground hits nothing there.
    const RayQuery_t down{.origin = {0.0f, 2.0f, 5.0f}, .direction = {0.0f, -1.0f, 0.0f}, .maxDistance = 10.0f};
    EXPECT_TRUE(physics->raycast(down).hit);
    EXPECT_FALSE(other->raycast(down).hit);
    factory()->destroyWorld(other);
    EXPECT_TRUE(physics->raycast(down).hit);  // ours lives on
}

TEST_F(Physics, FactoryRefusesBadLimits) {
    EXPECT_EQ(factory()->createWorld({.maxBodies = 0}), nullptr);
    EXPECT_EQ(factory()->createWorld({.maxBodies = ~0u}), nullptr);
}

TEST_F(Physics, FullWorldRefusesMoreBodies) {
    IPhysics* small = factory()->createWorld({.maxBodies = 2});
    ASSERT_NE(small, nullptr);
    const std::array descs{dynamicBox({0.0f, 0.0f, 0.0f}), dynamicBox({5.0f, 0.0f, 0.0f}), dynamicBox({9.0f, 0.0f, 0.0f})};
    std::array<BodyHandle_t, 3> bodies{};
    small->createBodies(descs, bodies);
    EXPECT_NE(bodies[1], 0u);
    EXPECT_EQ(bodies[2], 0u);
    EXPECT_EQ(small->stats().bodies, 2u);
    factory()->destroyWorld(small);
}

TEST_F(Physics, VariablesSetTheGravity) {
    auto* varSets = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(varSets, nullptr);
    IVars* vars = varSets->createVars();
    IPhysics* world = factory()->createWorld({.vars = vars});
    ASSERT_NE(world, nullptr);
    for (const char* name : {"phys_gravity_x", "phys_gravity_y", "phys_gravity_z", "phys_substeps", "phys_sleep"}) {
        EXPECT_TRUE(vars->defined(name)) << name;
    }
    EXPECT_FLOAT_EQ(vars->getFloat("phys_gravity_y"), -9.81f);
    std::ignore = vars->execute("phys_gravity_y 0; phys_gravity_x 5; phys_substeps 2");
    vars->commit();
    const BodyHandle_t body = world->createBody(dynamicBox({0.0f, 0.0f, 0.0f}));
    for (int i = 0; i < 64; ++i) {
        world->step(kDt);
    }
    const BodyState_t state = stateOf(*world, body);
    EXPECT_NEAR(state.linearVelocity.x, 5.0f, 0.05f);
    EXPECT_NEAR(state.linearVelocity.y, 0.0f, 0.001f);
    factory()->destroyWorld(world);
}

// ---- bodies ----

TEST_F(Physics, BodiesOfEveryShapeFallAndRest) {
    std::array descs{dynamicBox({-3.0f, 2.0f, 5.0f}), dynamicBox({0.0f, 2.0f, 5.0f}), dynamicBox({3.0f, 2.0f, 5.0f})};
    descs[1].shape = EBodyShape::kSphere;
    descs[2].shape = EBodyShape::kCapsule;  // stands on its end: 2 m high
    std::array<BodyHandle_t, 3> bodies{};
    physics->createBodies(descs, bodies);
    steps(*physics, 64 * 4);

    std::array<BodyState_t, 3> states{};
    physics->readStates(bodies, states);
    EXPECT_NEAR(states[0].position.y, 0.5f, 0.03f);
    EXPECT_NEAR(states[1].position.y, 0.5f, 0.03f);
    EXPECT_GT(states[2].position.y, 0.45f);
    EXPECT_LT(states[2].position.y, 1.03f);
    EXPECT_LT(glm::length(states[0].linearVelocity), 0.01f);
    EXPECT_FALSE(states[0].awake);
}

TEST_F(Physics, BadDescriptionsAreRefused) {
    BodyDesc_t flat = dynamicBox({0.0f, 5.0f, 0.0f});
    flat.halfExtents.y = 0.0f;
    BodyDesc_t weightless = dynamicBox({0.0f, 5.0f, 0.0f});
    weightless.density = 0.0f;
    BodyDesc_t nowhere = dynamicBox({0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f});
    EXPECT_EQ(physics->createBody(flat), 0u);
    EXPECT_EQ(physics->createBody(weightless), 0u);
    EXPECT_EQ(physics->createBody(nowhere), 0u);
    EXPECT_EQ(physics->createCharacter({.radius = 0.5f, .height = 0.8f}), 0u);
    EXPECT_NE(physics->createBody(staticBox({0.0f, 5.0f, 0.0f}, {1.0f, 0.01f, 1.0f})), 0u);  // thin is fine
}

TEST_F(Physics, StaleHandlesAreRefused) {
    const BodyHandle_t old = physics->createBody({.position = {0.0f, 5.0f, 0.0f}, .userData = 7});
    EXPECT_EQ(physics->bodyUserData(old), 7u);
    physics->destroyBodies({&old, 1});
    const BodyHandle_t reused = physics->createBody({.position = {1.0f, 5.0f, 0.0f}, .userData = 8});
    EXPECT_NE(old, reused);
    EXPECT_EQ(physics->bodyUserData(old), 0u);
    EXPECT_EQ(stateOf(*physics, old).body, 0u);

    const BodyState_t teleport{.body = old, .position = {9.0f, 9.0f, 9.0f}};
    physics->writeStates({&teleport, 1});
    physics->destroyBodies({&old, 1});  // twice: nothing happens
    EXPECT_FLOAT_EQ(stateOf(*physics, reused).position.x, 1.0f);
    EXPECT_EQ(physics->bodyUserData(0), 0u);
    EXPECT_EQ(physics->bodyUserData(~uint64_t{0}), 0u);
}

TEST_F(Physics, MismatchedSpansProcessTheShorterLength) {
    const std::array descs{dynamicBox({0.0f, 2.0f, 5.0f}), dynamicBox({3.0f, 2.0f, 5.0f}), dynamicBox({6.0f, 2.0f, 5.0f})};
    std::array<BodyHandle_t, 2> bodies{};
    physics->createBodies(descs, bodies);
    EXPECT_EQ(physics->stats().bodies, 4u);  // the map and two more

    std::array<BodyState_t, 3> states{};
    states[2].body = 99;
    physics->readStates(bodies, states);
    EXPECT_FLOAT_EQ(states[1].position.x, 3.0f);
    EXPECT_EQ(states[2].body, 99u);  // untouched
}

TEST_F(Physics, ImpulsesAndForcesPushDynamicBodies) {
    BodyDesc_t desc = dynamicBox({0.0f, 10.0f, 5.0f});
    desc.gravityScale = 0.0f;
    desc.angularDamping = 0.0f;
    std::array<BodyHandle_t, 2> bodies{};
    const std::array descs{desc, staticBox({9.0f, 10.0f, 9.0f}, glm::vec3{0.5f})};
    physics->createBodies(descs, bodies);
    // 1 m^3 at 1000 kg/m^3: 2000 N*s gives 2 m/s.
    const std::array impulses{BodyImpulse_t{.body = bodies[0], .linear = {2000.0f, 0.0f, 0.0f}, .angular = {0.0f, 100.0f, 0.0f}},
                              BodyImpulse_t{.body = bodies[1], .linear = {2000.0f, 0.0f, 0.0f}}};
    physics->applyImpulses(impulses);
    EXPECT_NEAR(stateOf(*physics, bodies[0]).linearVelocity.x, 2.0f, 0.01f);
    EXPECT_GT(stateOf(*physics, bodies[0]).angularVelocity.y, 0.1f);

    const BodyForce_t force{.body = bodies[0], .force = {0.0f, 0.0f, 64000.0f}};
    physics->applyForces({&force, 1});
    steps(*physics, 2);  // it acts over the first step only: 64 m/s^2 for 1/64 s
    EXPECT_NEAR(stateOf(*physics, bodies[0]).linearVelocity.z, 1.0f, 0.01f);
    EXPECT_FLOAT_EQ(stateOf(*physics, bodies[1]).position.x, 9.0f);
}

TEST_F(Physics, KinematicBodyFollowsItsVelocity) {
    BodyDesc_t desc = dynamicBox({0.0f, 5.0f, 5.0f});
    desc.type = EBodyType::kKinematic;
    const BodyHandle_t body = physics->createBody(desc);
    const BodyState_t state{.body = body, .position = desc.position, .linearVelocity = {1.0f, 0.0f, 0.0f}, .awake = true};
    physics->writeStates({&state, 1});
    steps(*physics, 64);
    EXPECT_NEAR(stateOf(*physics, body).position.x, 1.0f, 0.01f);
    EXPECT_NEAR(stateOf(*physics, body).position.y, 5.0f, 0.001f);
}

TEST_F(Physics, BulletDoesNotTunnel) {
    BodyDesc_t desc{.type = EBodyType::kDynamic, .shape = EBodyShape::kSphere, .radius = 0.05f, .position = {0.0f, 1.5f, 5.0f},
                    .linearVelocity = {0.0f, 0.0f, -400.0f}, .bullet = true};
    const BodyHandle_t bullet = physics->createBody(desc);
    steps(*physics, 8);
    EXPECT_GT(stateOf(*physics, bullet).position.z, -3.0f);
}

TEST_F(Physics, DestroyingTheSupportWakesWhatSleptOnIt) {
    const BodyHandle_t shelf = physics->createBody(staticBox({0.0f, 3.0f, 5.0f}, {1.0f, 0.1f, 1.0f}));
    const BodyHandle_t box = physics->createBody(dynamicBox({0.0f, 3.65f, 5.0f}));
    steps(*physics, 128);
    ASSERT_FALSE(stateOf(*physics, box).awake);
    physics->destroyBodies({&shelf, 1});
    steps(*physics, 128);
    EXPECT_NEAR(stateOf(*physics, box).position.y, 0.5f, 0.03f);
}

// ---- layers ----

TEST_F(Physics, LayersAndMasksDecideWhichBodiesMeet) {
    // A high bit: the whole 32 bits count. The map is on layer 1.
    constexpr uint32_t kGhost = 1u << 31;
    std::array descs{dynamicBox({-3.0f, 1.0f, 5.0f}), dynamicBox({0.0f, 1.0f, 5.0f}), dynamicBox({3.0f, 1.0f, 5.0f})};
    descs[1].layer = kGhost;
    descs[1].mask = kGhost;  // does not want the map
    descs[2].layer = kGhost;  // wants the map, whose mask has every layer
    std::array<BodyHandle_t, 3> bodies{};
    physics->createBodies(descs, bodies);
    steps(*physics, 64);
    EXPECT_NEAR(stateOf(*physics, bodies[0]).position.y, 0.5f, 0.03f);
    EXPECT_LT(stateOf(*physics, bodies[1]).position.y, -1.0f);
    EXPECT_NEAR(stateOf(*physics, bodies[2]).position.y, 0.5f, 0.03f);
}

TEST_F(Physics, LayersAndMasksDecideWhatBlocksACharacter) {
    BodyDesc_t fence = staticBox({2.0f, 1.0f, 5.0f}, {0.1f, 1.0f, 1.0f});
    fence.layer = 2;
    ASSERT_NE(physics->createBody(fence), 0u);
    const CharacterHandle_t blocked = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    const CharacterHandle_t passes = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}, .mask = 1});
    EXPECT_LT(move(blocked, {4.0f, -1.0f, 0.0f}, 1.0f).position.x, 1.9f);
    EXPECT_GT(move(passes, {4.0f, -1.0f, 0.0f}, 1.0f).position.x, 3.0f);
}

TEST_F(Physics, RayMaskPicksLayers) {
    BodyDesc_t glass = staticBox({0.0f, 1.0f, -1.0f}, {1.0f, 1.0f, 0.1f});
    glass.layer = 2;
    glass.mask = 0;  // the ray's mask alone decides
    const BodyHandle_t body = physics->createBody(glass);
    RayQuery_t ray{.origin = {0.0f, 1.0f, 0.0f}, .direction = {0.0f, 0.0f, -1.0f}, .maxDistance = 50.0f};
    EXPECT_EQ(physics->raycast(ray).body, body);
    ray.mask = 1;
    EXPECT_NEAR(physics->raycast(ray).distance, 3.0f, 0.01f);  // the wall behind it
    ray.mask = 4;
    EXPECT_FALSE(physics->raycast(ray).hit);
}

// ---- characters ----

TEST_F(Physics, CharacterFallsAndLandsOnTheGround) {
    const CharacterHandle_t character = physics->createCharacter({.position = {0.0f, 2.0f, 5.0f}, .userData = 42});
    ASSERT_NE(character, 0u);
    EXPECT_EQ(physics->characterUserData(character), 42u);
    EXPECT_FALSE(physics->moveCharacter(character, kFall, kDt).onGround);

    const CharacterResult_t landed = move(character, kFall, 1.0f);
    EXPECT_TRUE(landed.onGround);
    EXPECT_NEAR(landed.position.y, 0.0f, 0.05f);  // the origin is at the feet
    EXPECT_NEAR(landed.velocity.y, 0.0f, 0.01f);  // the ground took the fall
    EXPECT_NEAR(landed.groundNormal.y, 1.0f, 0.001f);
    const RayHit_t ground = physics->raycast({.origin = {0.0f, 2.0f, 5.0f}, .direction = {0.0f, -1.0f, 0.0f}});
    EXPECT_EQ(landed.groundBody, ground.body);
}

TEST_F(Physics, CharacterWalksOnTheGroundAtTheGivenSpeed) {
    const CharacterHandle_t character = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    std::ignore = move(character, kFall, 0.25f);
    const CharacterResult_t walked = move(character, {4.0f, -1.0f, 0.0f}, 1.0f);
    EXPECT_NEAR(walked.position.x, 4.0f, 0.2f);
    EXPECT_NEAR(walked.velocity.x, 4.0f, 0.01f);
    EXPECT_TRUE(walked.onGround);
}

TEST_F(Physics, WallStopsTheCharacter) {
    const CharacterHandle_t character = physics->createCharacter({});
    const CharacterResult_t blocked = move(character, {0.0f, -1.0f, -4.0f}, 2.0f);  // 8 m toward a wall 3 m away
    EXPECT_GT(blocked.position.z, -3.0f);
    EXPECT_NEAR(blocked.position.z, -3.0f + kRadius, 0.1f);
    EXPECT_NEAR(blocked.velocity.z, 0.0f, 0.01f);
}

TEST_F(Physics, CharacterSlidesAlongTheWall) {
    const CharacterHandle_t character = physics->createCharacter({});
    const CharacterResult_t slid = move(character, {2.0f, -1.0f, -4.0f}, 2.0f);
    EXPECT_GT(slid.position.z, -3.0f);
    EXPECT_GT(slid.position.x, 2.0f);  // the sideways part of the move is kept
}

TEST_F(Physics, MaxSlopeDecidesWhatIsGround) {
    BodyDesc_t ramp = staticBox({0.0f, 0.0f, 12.0f}, {3.0f, 0.5f, 3.0f});
    const float half = 0.5f * 0.5235988f;  // 30 degrees around z
    ramp.rotation = {std::cos(half), 0.0f, 0.0f, std::sin(half)};
    ASSERT_NE(physics->createBody(ramp), 0u);
    const CharacterHandle_t climber = physics->createCharacter({.position = {0.5f, 2.0f, 12.0f}});
    const CharacterHandle_t slipper = physics->createCharacter({.position = {0.5f, 2.0f, 12.0f}, .maxSlope = 0.35f});
    CharacterResult_t climbed;
    bool slipperStood = false;
    for (int i = 0; i < 40; ++i) {
        climbed = physics->moveCharacter(climber, kFall, kDt);
        const CharacterResult_t slipped = physics->moveCharacter(slipper, kFall, kDt);
        slipperStood |= slipped.onGround && slipped.position.y > 0.1f;
    }
    EXPECT_TRUE(climbed.onGround);
    EXPECT_NEAR(climbed.groundNormal.y, 0.866f, 0.01f);
    EXPECT_FALSE(slipperStood);
}

TEST_F(Physics, CapsuleSizeIsPerCharacter) {
    // A 1 m high passage.
    ASSERT_NE(physics->createBody(staticBox({3.0f, 1.5f, 5.0f}, {1.0f, 0.5f, 3.0f})), 0u);
    const CharacterHandle_t tall = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    const CharacterHandle_t small = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}, .radius = 0.2f, .height = 0.8f});
    EXPECT_NEAR(move(tall, {4.0f, -1.0f, 0.0f}, 1.5f).position.x, 2.0f - kRadius, 0.1f);
    EXPECT_GT(move(small, {4.0f, -1.0f, 0.0f}, 1.5f).position.x, 4.5f);
}

TEST_F(Physics, CrouchAndRefusedStandUp) {
    ASSERT_NE(physics->createBody(staticBox({3.0f, 1.7f, 5.0f}, {1.0f, 0.5f, 3.0f})), 0u);  // 1.2 m of room
    const CharacterHandle_t character = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    std::ignore = move(character, kFall, 0.25f);
    ASSERT_TRUE(resize(*physics, {.character = character, .height = 1.0f}));
    const CharacterResult_t under = move(character, {2.0f, -1.0f, 0.0f}, 1.5f);
    EXPECT_NEAR(under.position.x, 3.0f, 0.1f);
    EXPECT_NEAR(under.position.y, 0.0f, 0.05f);  // the feet stay

    EXPECT_FALSE(resize(*physics, {.character = character, .height = 1.8f}));
    EXPECT_GT(move(character, {2.0f, -1.0f, 0.0f}, 1.5f).position.x, 5.0f);  // still crouched, walks out
    EXPECT_TRUE(resize(*physics, {.character = character, .height = 1.8f}));
    EXPECT_FALSE(resize(*physics, {.character = character, .radius = 1.0f, .height = 1.0f}));  // no such capsule
    EXPECT_FALSE(resize(*physics, {.character = 0}));
}

TEST_F(Physics, WriteCharactersTeleports) {
    const CharacterHandle_t character = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    const CharacterState_t state{character, {10.0f, 0.0f, 10.0f}, {1.0f, 2.0f, 3.0f}};
    physics->writeCharacters({&state, 1});
    EXPECT_EQ(stateOfCharacter(*physics, character).position, state.position);
    EXPECT_EQ(stateOfCharacter(*physics, character).velocity, state.velocity);
    const CharacterResult_t result = physics->moveCharacter(character, {0.0f, -1.0f, 0.0f}, kDt);
    EXPECT_NEAR(result.position.x, 10.0f, 0.01f);
    EXPECT_NEAR(result.position.z, 10.0f, 0.01f);
}

TEST_F(Physics, BulkMoveEqualsOneByOne) {
    const std::array descs{CharacterDesc_t{.position = {-4.0f, 0.0f, 5.0f}}, CharacterDesc_t{.position = {0.0f, 1.0f, 5.0f}},
                           CharacterDesc_t{.position = {4.0f, 0.0f, 0.0f}}};
    std::array<CharacterHandle_t, 3> bulk{};
    std::array<CharacterHandle_t, 3> single{};
    physics->createCharacters(descs, bulk);
    physics->createCharacters(descs, single);
    const std::array velocities{glm::vec3{1.0f, -1.0f, 0.0f}, kFall, glm::vec3{0.0f, -1.0f, -4.0f}};
    std::array<CharacterMove_t, 3> moves{};
    for (std::size_t i = 0; i < moves.size(); ++i) {
        moves[i] = {bulk[i], velocities[i]};
    }
    std::array<CharacterResult_t, 3> results{};
    for (int tick = 0; tick < 64; ++tick) {
        physics->moveCharacters(moves, kDt, results);
        for (std::size_t i = 0; i < moves.size(); ++i) {
            EXPECT_EQ(physics->moveCharacter(single[i], velocities[i], kDt).position, results[i].position);
        }
    }
    physics->destroyCharacters(bulk);
    EXPECT_EQ(physics->stats().characters, 3u);
}

// The character on the right walks left into the one standing still. Returns how far apart they end up.
float gapAfterWalkingInto(IPhysics& physics, bool collisions, uint32_t rightMask = kPhysicsAllLayers) {
    physics.setCharacterCollisions(collisions);
    const CharacterHandle_t left = physics.createCharacter({.position = {0.0f, 0.0f, 10.0f}, .layer = 2});
    const CharacterHandle_t right = physics.createCharacter({.position = {2.0f, 0.0f, 10.0f}, .mask = rightMask});
    CharacterResult_t leftResult;
    CharacterResult_t rightResult;
    for (int i = 0; i < 64 * 2; ++i) {
        leftResult = physics.moveCharacter(left, {0.0f, -1.0f, 0.0f}, kDt);
        rightResult = physics.moveCharacter(right, {-3.0f, -1.0f, 0.0f}, kDt);
    }
    physics.destroyCharacters(std::array{left, right});
    return rightResult.position.x - leftResult.position.x;
}

TEST_F(Physics, CharactersBlockEachOtherOnlyWhenEnabled) {
    EXPECT_GT(gapAfterWalkingInto(*physics, true), 2.0f * kRadius - 0.1f);
    EXPECT_LT(gapAfterWalkingInto(*physics, false), 0.0f);      // walked straight through
    EXPECT_LT(gapAfterWalkingInto(*physics, true, 1u), 0.0f);  // the mask leaves the other one out
}

TEST_F(Physics, DestroyedCharacterNoLongerMoves) {
    const CharacterHandle_t character = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    physics->destroyCharacters({&character, 1});
    const CharacterHandle_t reused = physics->createCharacter({.position = {1.0f, 0.0f, 5.0f}});
    EXPECT_NE(character, reused);
    const CharacterResult_t result = physics->moveCharacter(character, {1.0f, 0.0f, 0.0f}, kDt);
    EXPECT_FALSE(result.onGround);
    EXPECT_EQ(result.position, glm::vec3{0.0f});
    EXPECT_EQ(stateOfCharacter(*physics, character).character, 0u);
    EXPECT_FLOAT_EQ(stateOfCharacter(*physics, reused).position.x, 1.0f);
}

// ---- queries ----

TEST_F(Physics, RaycastReportsDistancePointNormalAndBody) {
    const RayHit_t hit = physics->raycast({.origin = {0.0f, 1.0f, 0.0f}, .direction = {0.0f, 0.0f, -2.0f}, .maxDistance = 50.0f});
    ASSERT_TRUE(hit.hit);
    EXPECT_NEAR(hit.distance, 3.0f, 0.01f);  // metres, whatever the direction's length
    EXPECT_NEAR(hit.point.z, -3.0f, 0.01f);
    EXPECT_NEAR(hit.normal.z, 1.0f, 0.001f);
    EXPECT_NE(hit.body, 0u);
}

TEST_F(Physics, RaycastMissesWhenTooShortOrAimedAtNothing) {
    EXPECT_FALSE(physics->raycast({.origin = {0.0f, 1.0f, 0.0f}, .maxDistance = 2.0f}).hit);
    EXPECT_FALSE(physics->raycast({.origin = {0.0f, 1.0f, 0.0f}, .direction = {0.0f, 1.0f, 0.0f}}).hit);
    EXPECT_FALSE(physics->raycast({.origin = {0.0f, 1.0f, 0.0f}, .direction = glm::vec3{0.0f}}).hit);
}

// Characters are not part of the ray world (callers test them with rayCapsule).
TEST_F(Physics, RaycastDoesNotSeeCharactersOrSensors) {
    std::ignore = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}});
    std::ignore = physics->createBody({.position = {2.0f, 1.0f, 5.0f}, .sensor = true});
    EXPECT_FALSE(physics->raycast({.origin = {-5.0f, 1.0f, 5.0f}, .direction = {1.0f, 0.0f, 0.0f}, .maxDistance = 10.0f}).hit);
}

TEST_F(Physics, CastRaysAnswersEachRay) {
    const std::array rays{RayQuery_t{.origin = {0.0f, 1.0f, 0.0f}}, RayQuery_t{.origin = {0.0f, 1.0f, 0.0f}, .direction = {0.0f, 1.0f, 0.0f}},
                          RayQuery_t{.origin = {0.0f, 5.0f, 5.0f}, .direction = {0.0f, -1.0f, 0.0f}}};
    std::array<RayHit_t, 3> hits{};
    physics->castRays(rays, hits);
    EXPECT_NEAR(hits[0].distance, 3.0f, 0.01f);
    EXPECT_FALSE(hits[1].hit);
    EXPECT_NEAR(hits[2].distance, 5.0f, 0.01f);
}

TEST_F(Physics, OverlapsFindBodiesByMask) {
    std::array descs{dynamicBox({0.0f, 5.0f, 5.0f}), dynamicBox({2.0f, 5.0f, 5.0f}), dynamicBox({1.0f, 5.0f, 5.0f})};
    descs[1].layer = 2;
    descs[2].sensor = true;
    std::array<BodyHandle_t, 3> bodies{};
    physics->createBodies(descs, bodies);
    std::vector<BodyHandle_t> found{123};
    physics->overlapSphere({1.0f, 5.0f, 5.0f}, 1.0f, kPhysicsAllLayers, found);
    EXPECT_EQ(found, (std::vector{bodies[0], bodies[1]}));
    physics->overlapSphere({1.0f, 5.0f, 5.0f}, 1.0f, 2, found);
    EXPECT_EQ(found, std::vector{bodies[1]});
    // A thin box along x reaches the first; turned 90 degrees around y it does not.
    physics->overlapBox({-1.5f, 5.0f, 5.0f}, {1.2f, 0.1f, 0.1f}, {1.0f, 0.0f, 0.0f, 0.0f}, kPhysicsAllLayers, found);
    EXPECT_EQ(found, std::vector{bodies[0]});
    physics->overlapBox({-1.5f, 5.0f, 5.0f}, {1.2f, 0.1f, 0.1f}, {0.70710678f, 0.0f, 0.70710678f, 0.0f}, kPhysicsAllLayers, found);
    EXPECT_TRUE(found.empty());
}

// ---- events ----

TEST_F(Physics, ContactEventsBeginAndEndOnce) {
    const BodyHandle_t box = physics->createBody(dynamicBox({0.0f, 1.0f, 5.0f}));
    steps(*physics, 64 * 3);
    ASSERT_FALSE(stateOf(*physics, box).awake);
    PhysicsEvents_t events;
    physics->takeEvents(events);
    ASSERT_EQ(events.contactBegins.size(), 1u);
    EXPECT_LT(events.contactBegins[0].bodyA, events.contactBegins[0].bodyB);
    EXPECT_EQ(events.contactBegins[0].bodyB, box);
    EXPECT_NEAR(events.contactBegins[0].normal.y, 1.0f, 0.01f);  // from the ground to the box
    EXPECT_NEAR(events.contactBegins[0].point.y, 0.0f, 0.05f);
    EXPECT_TRUE(events.contactEnds.empty());  // asleep is still touching

    const BodyState_t lifted{.body = box, .position = {0.0f, 8.0f, 5.0f}, .awake = true};
    physics->writeStates({&lifted, 1});
    steps(*physics, 2);
    physics->takeEvents(events);
    EXPECT_TRUE(events.contactBegins.empty());
    ASSERT_EQ(events.contactEnds.size(), 1u);
    EXPECT_EQ(events.contactEnds[0].bodyB, box);
    physics->takeEvents(events);
    EXPECT_TRUE(events.contactEnds.empty());
}

TEST_F(Physics, WakingUpInPlaceGivesNoNewContact) {
    const BodyHandle_t box = physics->createBody(dynamicBox({0.0f, 0.6f, 5.0f}));
    steps(*physics, 64 * 3);
    ASSERT_FALSE(stateOf(*physics, box).awake);
    PhysicsEvents_t events;
    physics->takeEvents(events);
    BodyState_t state = stateOf(*physics, box);
    state.awake = true;
    physics->writeStates({&state, 1});
    steps(*physics, 64 * 3);
    physics->takeEvents(events);
    EXPECT_TRUE(events.contactBegins.empty());
    EXPECT_TRUE(events.contactEnds.empty());
}

TEST_F(Physics, DestroyedBodyEndsItsContacts) {
    const BodyHandle_t box = physics->createBody(dynamicBox({0.0f, 0.5f, 5.0f}));
    steps(*physics, 8);
    PhysicsEvents_t events;
    physics->takeEvents(events);
    ASSERT_EQ(events.contactBegins.size(), 1u);
    physics->destroyBodies({&box, 1});
    steps(*physics, 2);
    physics->takeEvents(events);
    ASSERT_EQ(events.contactEnds.size(), 1u);
    EXPECT_EQ(events.contactEnds[0].bodyB, box);
}

TEST_F(Physics, SensorReportsBodiesWithoutPushing) {
    const BodyHandle_t sensor = physics->createBody({.halfExtents = glm::vec3{1.0f}, .position = {0.0f, 5.0f, 5.0f}, .sensor = true});
    const BodyHandle_t box = physics->createBody(dynamicBox({0.0f, 8.0f, 5.0f}));
    steps(*physics, 64 * 3);
    EXPECT_NEAR(stateOf(*physics, box).position.y, 0.5f, 0.03f);  // fell through
    PhysicsEvents_t events;
    physics->takeEvents(events);
    ASSERT_EQ(events.sensorBegins.size(), 1u);
    ASSERT_EQ(events.sensorEnds.size(), 1u);
    EXPECT_EQ(events.sensorBegins[0].sensor, sensor);
    EXPECT_EQ(events.sensorBegins[0].body, box);
    EXPECT_EQ(events.sensorBegins[0].character, 0u);
    EXPECT_EQ(events.sensorEnds[0].body, box);
}

TEST_F(Physics, SensorReportsCharactersByLayer) {
    BodyDesc_t zone{.halfExtents = glm::vec3{1.0f}, .position = {3.0f, 1.0f, 5.0f}, .sensor = true, .mask = 2};
    const BodyHandle_t sensor = physics->createBody(zone);
    const CharacterHandle_t seen = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}, .layer = 2});
    const CharacterHandle_t unseen = physics->createCharacter({.position = {0.0f, 0.0f, 5.0f}, .layer = 4});
    for (int i = 0; i < 64 * 2; ++i) {
        std::ignore = physics->moveCharacter(seen, {4.0f, -1.0f, 0.0f}, kDt);
        std::ignore = physics->moveCharacter(unseen, {4.0f, -1.0f, 0.0f}, kDt);
        physics->step(kDt);
    }
    EXPECT_GT(stateOfCharacter(*physics, seen).position.x, 6.0f);  // walked through
    PhysicsEvents_t events;
    physics->takeEvents(events);
    ASSERT_EQ(events.sensorBegins.size(), 1u);
    ASSERT_EQ(events.sensorEnds.size(), 1u);
    EXPECT_EQ(events.sensorBegins[0].sensor, sensor);
    EXPECT_EQ(events.sensorBegins[0].character, seen);
    EXPECT_EQ(events.sensorBegins[0].body, 0u);
}

// ---- rollback and replication ----

// A pile of boxes, a player walking into it, one crouched. Every tick has its own input.
struct Scene_t {
    std::vector<BodyHandle_t> bodies;
    std::array<CharacterHandle_t, 2> characters{};
};

Scene_t buildScene(IPhysics& physics) {
    Scene_t scene;
    std::vector<BodyDesc_t> descs;
    for (int i = 0; i < 12; ++i) {
        BodyDesc_t desc = dynamicBox({0.3f * static_cast<float>(i % 3), 0.5f + 1.1f * static_cast<float>(i), 5.0f});
        desc.density = 20.0f;
        descs.push_back(desc);
    }
    scene.bodies.resize(descs.size());
    physics.createBodies(descs, scene.bodies);
    const std::array characters{CharacterDesc_t{.position = {-3.0f, 0.0f, 5.0f}}, CharacterDesc_t{.position = {4.0f, 0.0f, 5.0f}}};
    physics.createCharacters(characters, scene.characters);
    physics.setCharacterCollisions(true);
    return scene;
}

void tick(IPhysics& physics, const Scene_t& scene, int number) {
    const float speed = number % 20 < 15 ? 3.0f : -1.0f;
    const std::array moves{CharacterMove_t{scene.characters[0], {speed, -2.0f, 0.0f}},
                           CharacterMove_t{scene.characters[1], {-speed, -2.0f, 0.2f}}};
    std::array<CharacterResult_t, 2> results{};
    physics.moveCharacters(moves, kDt, results);
    if (number % 30 == 0) {
        const BodyImpulse_t impulse{.body = scene.bodies[3], .linear = {10.0f, 40.0f, 0.0f}};
        physics.applyImpulses({&impulse, 1});
    }
    physics.step(kDt);
}

std::vector<BodyState_t> bodyStates(const IPhysics& physics, const Scene_t& scene) {
    std::vector<BodyState_t> states(scene.bodies.size());
    physics.readStates(scene.bodies, states);
    return states;
}

void expectSameScene(const std::vector<BodyState_t>& a, const std::vector<BodyState_t>& b) {
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        expectSame(a[i], b[i]);
    }
}

TEST_F(Physics, RestoredStateRepeatsExactly) {
    const Scene_t scene = buildScene(*physics);
    for (int i = 0; i < 40; ++i) {
        tick(*physics, scene, i);
    }
    std::vector<std::byte> saved;
    physics->saveState(saved);
    PhysicsEvents_t events;
    physics->takeEvents(events);

    for (int i = 40; i < 140; ++i) {
        tick(*physics, scene, i);
    }
    const std::vector<BodyState_t> first = bodyStates(*physics, scene);
    const CharacterState_t firstWalker = stateOfCharacter(*physics, scene.characters[0]);
    PhysicsEvents_t firstEvents;
    physics->takeEvents(firstEvents);
    ASSERT_TRUE(resize(*physics, {.character = scene.characters[0], .height = 1.0f}));  // the size is part of the state

    ASSERT_TRUE(physics->restoreState(saved));
    std::vector<std::byte> again;
    physics->saveState(again);
    EXPECT_EQ(again, saved);
    for (int i = 40; i < 140; ++i) {
        tick(*physics, scene, i);
    }
    expectSameScene(bodyStates(*physics, scene), first);
    EXPECT_EQ(stateOfCharacter(*physics, scene.characters[0]).position, firstWalker.position);
    EXPECT_EQ(stateOfCharacter(*physics, scene.characters[0]).velocity, firstWalker.velocity);
    PhysicsEvents_t secondEvents;
    physics->takeEvents(secondEvents);
    ASSERT_EQ(secondEvents.contactBegins.size(), firstEvents.contactBegins.size());
    ASSERT_EQ(secondEvents.contactEnds.size(), firstEvents.contactEnds.size());
    for (std::size_t i = 0; i < firstEvents.contactBegins.size(); ++i) {
        EXPECT_EQ(secondEvents.contactBegins[i].bodyA, firstEvents.contactBegins[i].bodyA);
        EXPECT_EQ(secondEvents.contactBegins[i].bodyB, firstEvents.contactBegins[i].bodyB);
        EXPECT_EQ(secondEvents.contactBegins[i].point, firstEvents.contactBegins[i].point);
    }
}

TEST_F(Physics, RestoreRefusesDamagedBytes) {
    const Scene_t scene = buildScene(*physics);
    for (int i = 0; i < 20; ++i) {
        tick(*physics, scene, i);
    }
    std::vector<std::byte> saved;
    physics->saveState(saved);
    tick(*physics, scene, 20);
    const std::vector<BodyState_t> now = bodyStates(*physics, scene);

    EXPECT_FALSE(physics->restoreState({}));
    EXPECT_FALSE(physics->restoreState(std::vector<std::byte>(1000, std::byte{0xFF})));
    EXPECT_FALSE(physics->restoreState(std::span(saved).first(saved.size() / 2)));
    std::vector<std::byte> flipped = saved;
    flipped[flipped.size() / 2] ^= std::byte{1};
    EXPECT_FALSE(physics->restoreState(flipped));
    expectSameScene(bodyStates(*physics, scene), now);  // nothing changed
    EXPECT_TRUE(physics->restoreState(saved));
}

TEST_F(Physics, RestoreRefusesAnotherSetOfBodiesOrCharacters) {
    const Scene_t scene = buildScene(*physics);
    std::vector<std::byte> saved;
    physics->saveState(saved);
    const BodyHandle_t extra = physics->createBody(dynamicBox({10.0f, 5.0f, 5.0f}));
    EXPECT_FALSE(physics->restoreState(saved));
    EXPECT_FLOAT_EQ(stateOf(*physics, extra).position.y, 5.0f);
    physics->destroyBodies({&extra, 1});
    EXPECT_TRUE(physics->restoreState(saved));

    physics->destroyCharacters({&scene.characters[1], 1});
    EXPECT_FALSE(physics->restoreState(saved));
    std::ignore = physics->createCharacter({.position = {4.0f, 0.0f, 5.0f}});  // the slot is the same, the character is not
    EXPECT_FALSE(physics->restoreState(saved));
}

// A second world in the same process, built like the fixture's.
class PhysicsPair : public Physics {
protected:
    void SetUp() override {
        Physics::SetUp();
        client = factory()->createWorld({});
        ASSERT_NE(client, nullptr);
        buildMap(*client);
    }

    void TearDown() override {
        if (client != nullptr) {
            factory()->destroyWorld(client);
        }
        Physics::TearDown();
    }

    IPhysics* client = nullptr;
};

TEST_F(PhysicsPair, WorldsAreIndependentAndRepeatEachOther) {
    const Scene_t onServer = buildScene(*physics);
    const Scene_t onClient = buildScene(*client);
    EXPECT_EQ(onServer.bodies, onClient.bodies);  // same order of creation, same handles
    const std::vector<BodyState_t> start = bodyStates(*client, onClient);
    for (int i = 0; i < 60; ++i) {
        tick(*physics, onServer, i);
    }
    expectSameScene(bodyStates(*client, onClient), start);  // the server's steps did not touch it
    for (int i = 0; i < 60; ++i) {
        tick(*client, onClient, i);
    }
    expectSameScene(bodyStates(*client, onClient), bodyStates(*physics, onServer));
}

TEST_F(PhysicsPair, AwakeStatesKeepAClientInStep) {
    const Scene_t onServer = buildScene(*physics);
    const Scene_t onClient = buildScene(*client);
    std::vector<BodyState_t> snapshot;
    for (int i = 0; i < 64 * 10; ++i) {
        physics->step(kDt);  // the client never steps: only snapshots move it
        physics->awakeStates(snapshot);
        EXPECT_TRUE(std::ranges::is_sorted(snapshot, {}, &BodyState_t::body));
        client->writeStates(snapshot);
    }
    physics->step(kDt);
    physics->awakeStates(snapshot);
    EXPECT_TRUE(snapshot.empty());  // everything sleeps, and the last snapshots said so
    expectSameScene(bodyStates(*client, onClient), bodyStates(*physics, onServer));
}

TEST_F(PhysicsPair, ClientPredictsItsOwnCharacterFromAServerState) {
    const CharacterHandle_t onServer = physics->createCharacter({.position = {0.0f, 0.0f, 0.0f}});
    const CharacterHandle_t onClient = client->createCharacter({.position = {0.0f, 0.0f, 0.0f}});
    std::vector<glm::vec3> inputs;
    for (int i = 0; i < 40; ++i) {
        inputs.push_back({1.0f, -1.0f, i % 2 == 0 ? -4.0f : -2.0f});
    }
    CharacterState_t acknowledged;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        std::ignore = physics->moveCharacter(onServer, inputs[i], kDt);
        if (i == 19) {
            acknowledged = stateOfCharacter(*physics, onServer);
        }
    }
    acknowledged.character = onClient;
    client->writeCharacters({&acknowledged, 1});
    for (std::size_t i = 20; i < inputs.size(); ++i) {
        std::ignore = client->moveCharacter(onClient, inputs[i], kDt);
    }
    EXPECT_EQ(stateOfCharacter(*client, onClient).position, stateOfCharacter(*physics, onServer).position);
}

}  // namespace
