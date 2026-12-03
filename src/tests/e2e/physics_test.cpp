#include "engine/interface/i_physics.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

namespace {

using namespace zigzag;

constexpr float kDt = 1.0f / 64.0f;
constexpr glm::vec3 kFall{0.0f, -5.0f, 0.0f};

// A fresh physics world per test: ground (top at y=0) and a wall whose near face is at z=-3.
class Physics : public testing::Test {
protected:
    void SetUp() override {
        auto* factory = e2e::interfaceOf<IPhysicsFactory>("physics", kPhysicsFactoryInterface);
        ASSERT_NE(factory, nullptr);
        physics = factory->createWorld();
        ASSERT_NE(physics, nullptr);
        ASSERT_TRUE(physics->initialize());
        physics->addStaticBox({0.0f, -0.5f, 0.0f}, {30.0f, 0.5f, 30.0f});
        physics->addStaticBox({0.0f, 1.5f, -3.5f}, {5.0f, 1.5f, 0.5f});
    }

    void TearDown() override {
        if (physics != nullptr) {
            physics->shutdown();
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

TEST_F(Physics, FactoryGivesEachUserItsOwnWorld) {
    auto* factory = e2e::interfaceOf<IPhysicsFactory>("physics", kPhysicsFactoryInterface);
    IPhysics* other = factory->createWorld();
    ASSERT_NE(other, nullptr);
    EXPECT_NE(other, physics);
    ASSERT_TRUE(other->initialize());
    // The other world is empty: the ray that hits our ground hits nothing there.
    EXPECT_TRUE(physics->raycast({0.0f, 2.0f, 5.0f}, {0.0f, -1.0f, 0.0f}, 10.0f).hit);
    EXPECT_FALSE(other->raycast({0.0f, 2.0f, 5.0f}, {0.0f, -1.0f, 0.0f}, 10.0f).hit);
    other->shutdown();
}

TEST_F(Physics, CharacterFallsAndLandsOnTheGround) {
    const CharacterHandle_t character = physics->createCharacter({0.0f, 2.0f, 5.0f});
    ASSERT_NE(character, 0u);
    EXPECT_FALSE(physics->moveCharacter(character, kFall, kDt).onGround);

    const CharacterResult_t landed = move(character, kFall, 1.0f);
    EXPECT_TRUE(landed.onGround);
    EXPECT_NEAR(landed.position.y, 0.0f, 0.05f);  // the origin is at the feet
}

TEST_F(Physics, CharacterWalksOnTheGroundAtTheGivenSpeed) {
    const CharacterHandle_t character = physics->createCharacter({0.0f, 0.0f, 5.0f});
    std::ignore = move(character, kFall, 0.25f);
    const CharacterResult_t walked = move(character, {4.0f, -1.0f, 0.0f}, 1.0f);
    EXPECT_NEAR(walked.position.x, 4.0f, 0.2f);
    EXPECT_TRUE(walked.onGround);
}

TEST_F(Physics, WallStopsTheCharacter) {
    const CharacterHandle_t character = physics->createCharacter({0.0f, 0.0f, 0.0f});
    const CharacterResult_t blocked = move(character, {0.0f, -1.0f, -4.0f}, 2.0f);  // 8 m toward a wall 3 m away
    EXPECT_GT(blocked.position.z, -3.0f);
    EXPECT_NEAR(blocked.position.z, -3.0f + kCharacterRadius, 0.1f);
}

TEST_F(Physics, CharacterSlidesAlongTheWall) {
    const CharacterHandle_t character = physics->createCharacter({0.0f, 0.0f, 0.0f});
    const CharacterResult_t slid = move(character, {2.0f, -1.0f, -4.0f}, 2.0f);
    EXPECT_GT(slid.position.z, -3.0f);
    EXPECT_GT(slid.position.x, 2.0f);  // the sideways part of the move is kept
}

TEST_F(Physics, RaycastReportsDistanceAndPoint) {
    const RayHit_t hit = physics->raycast({0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 50.0f);
    ASSERT_TRUE(hit.hit);
    EXPECT_NEAR(hit.distance, 3.0f, 0.01f);
    EXPECT_NEAR(hit.point.z, -3.0f, 0.01f);
}

TEST_F(Physics, RaycastMissesWhenTooShortOrAimedAtNothing) {
    EXPECT_FALSE(physics->raycast({0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, 2.0f).hit);
    EXPECT_FALSE(physics->raycast({0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 50.0f).hit);
}

// Characters are not part of the ray world (callers test them with rayCapsule).
TEST_F(Physics, RaycastDoesNotSeeCharacters) {
    std::ignore = physics->createCharacter({0.0f, 0.0f, 5.0f});
    EXPECT_FALSE(physics->raycast({-5.0f, 1.0f, 5.0f}, {1.0f, 0.0f, 0.0f}, 10.0f).hit);
}

TEST_F(Physics, SetCharacterPositionTeleports) {
    const CharacterHandle_t character = physics->createCharacter({0.0f, 0.0f, 5.0f});
    physics->setCharacterPosition(character, {10.0f, 0.0f, 10.0f});
    const CharacterResult_t result = physics->moveCharacter(character, {0.0f, -1.0f, 0.0f}, kDt);
    EXPECT_NEAR(result.position.x, 10.0f, 0.01f);
    EXPECT_NEAR(result.position.z, 10.0f, 0.01f);
}

// The character on the right walks left into the one standing still. Returns how far apart they end up.
float gapAfterWalkingInto(IPhysics& physics, bool collisions) {
    physics.setCharacterCollisions(collisions);
    const CharacterHandle_t left = physics.createCharacter({0.0f, 0.0f, 10.0f});
    const CharacterHandle_t right = physics.createCharacter({2.0f, 0.0f, 10.0f});
    CharacterResult_t leftResult;
    CharacterResult_t rightResult;
    for (int i = 0; i < 64 * 2; ++i) {
        leftResult = physics.moveCharacter(left, {0.0f, -1.0f, 0.0f}, kDt);
        rightResult = physics.moveCharacter(right, {-3.0f, -1.0f, 0.0f}, kDt);
    }
    physics.destroyCharacter(left);
    physics.destroyCharacter(right);
    return rightResult.position.x - leftResult.position.x;
}

TEST_F(Physics, CharactersBlockEachOtherOnlyWhenEnabled) {
    EXPECT_GT(gapAfterWalkingInto(*physics, true), 2.0f * kCharacterRadius - 0.1f);
    EXPECT_LT(gapAfterWalkingInto(*physics, false), 0.0f);  // walked straight through
}

TEST_F(Physics, DestroyedCharacterNoLongerMoves) {
    const CharacterHandle_t character = physics->createCharacter({0.0f, 0.0f, 5.0f});
    physics->destroyCharacter(character);
    const CharacterResult_t result = physics->moveCharacter(character, {1.0f, 0.0f, 0.0f}, kDt);
    EXPECT_FALSE(result.onGround);
    EXPECT_EQ(result.position, glm::vec3{0.0f});
}

}  // namespace
