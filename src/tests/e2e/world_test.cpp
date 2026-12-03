#include "engine/interface/i_world.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace {

using namespace zigzag;

constexpr float kEpsilon = 1e-4f;

void expectNear(const glm::vec3& actual, const glm::vec3& expected) {
    EXPECT_NEAR(actual.x, expected.x, kEpsilon);
    EXPECT_NEAR(actual.y, expected.y, kEpsilon);
    EXPECT_NEAR(actual.z, expected.z, kEpsilon);
}

[[nodiscard]] std::vector<EntityId_t> sorted(std::vector<EntityId_t> ids) {
    std::ranges::sort(ids);
    return ids;
}

// A fresh world per test: one pawn, one bot controller driving it, one protected player controller with nothing.
class World : public testing::Test {
protected:
    void SetUp() override {
        factory = e2e::interfaceOf<IWorldFactory>("world", kWorldFactoryInterface);
        ASSERT_NE(factory, nullptr);
        world = factory->createWorld();
        ASSERT_NE(world, nullptr);

        pawn = world->create();
        ASSERT_TRUE(world->makePawn(pawn));
        bot = world->createController(false);
        player = world->createController(true);
        ASSERT_TRUE(world->possess(bot, pawn));
    }

    void TearDown() override {
        if (factory != nullptr && world != nullptr) {
            factory->destroyWorld(world);
        }
    }

    void expectEvent(EWorldEvent type, EntityId_t entity, EntityId_t other) const {
        const std::optional<WorldEvent_t> event = world->nextEvent();
        ASSERT_TRUE(event.has_value());
        EXPECT_EQ(event->type, type);
        EXPECT_EQ(event->entity, entity);
        EXPECT_EQ(event->other, other);
    }

    [[nodiscard]] glm::vec3 position(EntityId_t entity) const { return glm::vec3{world->world(entity)[3]}; }

    [[nodiscard]] EntityId_t createAt(const glm::vec3& translation) const {
        const EntityId_t entity = world->create();
        world->setLocal(entity, Transform_t{.translation = translation});
        return entity;
    }

    IWorldFactory* factory = nullptr;
    IWorld* world = nullptr;
    EntityId_t pawn = kInvalidEntity;
    EntityId_t bot = kInvalidEntity;
    EntityId_t player = kInvalidEntity;
};

// --- Control: the same cases and expectations as the former control:: unit tests ---

TEST_F(World, PossessLinksBothWays) {
    EXPECT_EQ(world->pawnOf(bot), pawn);
    EXPECT_EQ(world->controllerOf(pawn), bot);
    EXPECT_EQ(world->pawnOf(player), kInvalidEntity);
}

TEST_F(World, UnpossessLeavesThePawnFree) {
    world->unpossess(bot);
    EXPECT_EQ(world->pawnOf(bot), kInvalidEntity);
    EXPECT_EQ(world->controllerOf(pawn), kInvalidEntity);
}

TEST_F(World, TakeOverThenReleaseGivesThePawnBack) {
    ASSERT_TRUE(world->possess(player, pawn));
    EXPECT_EQ(world->controllerOf(pawn), player);
    EXPECT_EQ(world->pawnOf(bot), kInvalidEntity);

    world->unpossess(player);
    EXPECT_EQ(world->controllerOf(pawn), bot);  // the displaced controller drives it again
    EXPECT_EQ(world->pawnOf(bot), pawn);
}

TEST_F(World, ProtectedPawnCannotBeTakenOver) {
    const EntityId_t playerPawn = world->create();
    ASSERT_TRUE(world->makePawn(playerPawn));
    ASSERT_TRUE(world->possess(player, playerPawn));

    const EntityId_t other = world->createController(false);
    EXPECT_FALSE(world->possess(other, playerPawn));
    EXPECT_EQ(world->controllerOf(playerPawn), player);
}

TEST_F(World, PossessingANewPawnReleasesTheOldOne) {
    const EntityId_t second = world->create();
    ASSERT_TRUE(world->makePawn(second));
    ASSERT_TRUE(world->possess(bot, second));
    EXPECT_EQ(world->pawnOf(bot), second);
    EXPECT_EQ(world->controllerOf(pawn), kInvalidEntity);
}

TEST_F(World, ViewTargetWatchesWithoutDriving) {
    EXPECT_TRUE(world->setViewTarget(player, pawn));
    EXPECT_EQ(world->viewTarget(player), pawn);
    EXPECT_EQ(world->controllerOf(pawn), bot);  // still driven by the bot

    world->clearViewTarget(player);
    EXPECT_EQ(world->viewTarget(player), kInvalidEntity);
    EXPECT_EQ(world->viewTarget(bot), pawn);  // nothing watched: its own pawn
}

TEST_F(World, ViewTargetMustBeAPawn) {
    EXPECT_FALSE(world->setViewTarget(player, bot));
}

TEST_F(World, DestroyingAPawnClearsItsLinks) {
    ASSERT_TRUE(world->setViewTarget(player, pawn));
    ASSERT_TRUE(world->destroy(pawn, EDestroyChildren::kDestroy));
    EXPECT_EQ(world->pawnOf(bot), kInvalidEntity);
    EXPECT_EQ(world->viewTarget(player), kInvalidEntity);
}

TEST_F(World, DestroyingTheDriverReturnsThePawnToTheDisplacedOne) {
    ASSERT_TRUE(world->possess(player, pawn));
    ASSERT_TRUE(world->destroy(player, EDestroyChildren::kDestroy));
    EXPECT_EQ(world->controllerOf(pawn), bot);
}

// --- Entities ---

TEST_F(World, StaleHandleIsRefusedAfterDestroy) {
    const EntityId_t first = world->create();
    ASSERT_TRUE(world->destroy(first, EDestroyChildren::kDestroy));
    const EntityId_t second = world->create();  // may reuse the index, never the handle

    EXPECT_NE(first, second);
    EXPECT_FALSE(world->alive(first));
    EXPECT_TRUE(world->alive(second));
    EXPECT_FALSE(world->alive(kInvalidEntity));
    EXPECT_FALSE(world->destroy(first, EDestroyChildren::kDestroy));

    world->setName(first, "ghost");
    EXPECT_EQ(world->name(second), "");
    EXPECT_EQ(world->name(first), "");
}

TEST_F(World, NamesTagsAndUserDataRoundTrip) {
    constexpr uint64_t kEnemy = 1u << 0;
    constexpr uint64_t kLoot = 1u << 1;
    const EntityId_t a = world->create();
    const EntityId_t b = world->create();
    world->setName(a, "door");
    world->setName(b, "door");
    world->setTags(a, kEnemy);
    world->setTags(b, kEnemy | kLoot);
    world->setUserData(a, 0x1234'5678'9abc'def0ull);
    world->setEnabled(b, false);

    EXPECT_EQ(world->name(a), "door");
    EXPECT_EQ(world->tags(b), kEnemy | kLoot);
    EXPECT_EQ(world->userData(a), 0x1234'5678'9abc'def0ull);
    EXPECT_EQ(world->userData(b), 0u);
    EXPECT_TRUE(world->enabled(a));
    EXPECT_FALSE(world->enabled(b));

    EXPECT_EQ(sorted(world->byName("door")), sorted({a, b}));
    EXPECT_TRUE(world->byName("window").empty());
    EXPECT_EQ(world->byTag(kLoot), std::vector<EntityId_t>{b});
    EXPECT_EQ(sorted(world->byTag(kEnemy)), sorted({a, b}));
    EXPECT_EQ(world->count(), 5u);  // pawn, bot, player, a, b
    EXPECT_EQ(sorted(world->all()), sorted({pawn, bot, player, a, b}));
}

// --- Transform hierarchy ---

TEST_F(World, ChildWorldMatrixFollowsTheParent) {
    const EntityId_t parent = world->create();
    world->setLocal(parent, Transform_t{.translation = {10.0f, 0.0f, 0.0f}, .scale = glm::vec3{2.0f}});
    const EntityId_t child = createAt({1.0f, 0.0f, 0.0f});
    const EntityId_t grandchild = createAt({0.0f, 1.0f, 0.0f});
    ASSERT_TRUE(world->setParent(child, parent, EReparent::kKeepLocal));
    ASSERT_TRUE(world->setParent(grandchild, child, EReparent::kKeepLocal));

    expectNear(position(child), {12.0f, 0.0f, 0.0f});
    expectNear(position(grandchild), {12.0f, 2.0f, 0.0f});

    world->setLocal(parent, Transform_t{.translation = {0.0f, 5.0f, 0.0f}});
    expectNear(position(child), {1.0f, 5.0f, 0.0f});
    expectNear(position(grandchild), {1.0f, 6.0f, 0.0f});
    EXPECT_EQ(world->children(parent), std::vector<EntityId_t>{child});
    EXPECT_EQ(world->parent(grandchild), child);
}

TEST_F(World, TwoDimensionalRotationAroundZ) {
    const EntityId_t parent = world->create();
    world->setLocal(parent, Transform_t{.rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3{0.0f, 0.0f, 1.0f})});
    const EntityId_t child = createAt({1.0f, 0.0f, 0.0f});
    ASSERT_TRUE(world->setParent(child, parent, EReparent::kKeepLocal));
    expectNear(position(child), {0.0f, 1.0f, 0.0f});
}

TEST_F(World, ReparentKeepsWorldOrLocalAsAsked) {
    const EntityId_t parent = createAt({10.0f, 0.0f, 0.0f});
    const EntityId_t kept = createAt({1.0f, 0.0f, 0.0f});
    const EntityId_t moved = createAt({1.0f, 0.0f, 0.0f});

    ASSERT_TRUE(world->setParent(kept, parent, EReparent::kKeepWorld));
    expectNear(position(kept), {1.0f, 0.0f, 0.0f});
    expectNear(world->local(kept).translation, {-9.0f, 0.0f, 0.0f});

    ASSERT_TRUE(world->setParent(moved, parent, EReparent::kKeepLocal));
    expectNear(position(moved), {11.0f, 0.0f, 0.0f});

    ASSERT_TRUE(world->setParent(moved, kInvalidEntity, EReparent::kKeepWorld));  // back to a root, stays put
    expectNear(position(moved), {11.0f, 0.0f, 0.0f});
    EXPECT_EQ(world->parent(moved), kInvalidEntity);
}

TEST_F(World, ReparentRefusesACycle) {
    const EntityId_t a = world->create();
    const EntityId_t b = world->create();
    ASSERT_TRUE(world->setParent(b, a, EReparent::kKeepLocal));
    EXPECT_FALSE(world->setParent(a, b, EReparent::kKeepLocal));
    EXPECT_FALSE(world->setParent(a, a, EReparent::kKeepLocal));
    EXPECT_EQ(world->parent(a), kInvalidEntity);
}

TEST_F(World, DestroyingAParentDestroysOrReleasesChildren) {
    const EntityId_t parent = createAt({5.0f, 0.0f, 0.0f});
    const EntityId_t child = createAt({1.0f, 0.0f, 0.0f});
    const EntityId_t grandchild = world->create();
    ASSERT_TRUE(world->setParent(child, parent, EReparent::kKeepLocal));
    ASSERT_TRUE(world->setParent(grandchild, child, EReparent::kKeepLocal));
    ASSERT_TRUE(world->destroy(parent, EDestroyChildren::kDestroy));
    EXPECT_FALSE(world->alive(child));
    EXPECT_FALSE(world->alive(grandchild));

    const EntityId_t other = createAt({5.0f, 0.0f, 0.0f});
    const EntityId_t released = createAt({1.0f, 0.0f, 0.0f});
    ASSERT_TRUE(world->setParent(released, other, EReparent::kKeepLocal));
    ASSERT_TRUE(world->destroy(other, EDestroyChildren::kRelease));
    ASSERT_TRUE(world->alive(released));
    EXPECT_EQ(world->parent(released), kInvalidEntity);
    expectNear(position(released), {6.0f, 0.0f, 0.0f});  // keeps its world position
}

TEST_F(World, DestroyingAVehicleClearsThePossessionOfItsPawn) {
    const EntityId_t vehicle = world->create();
    ASSERT_TRUE(world->setParent(pawn, vehicle, EReparent::kKeepLocal));
    ASSERT_TRUE(world->destroy(vehicle, EDestroyChildren::kDestroy));
    EXPECT_FALSE(world->alive(pawn));
    EXPECT_EQ(world->pawnOf(bot), kInvalidEntity);
}

// --- Events ---

TEST_F(World, EventsArriveInOrder) {
    expectEvent(EWorldEvent::kCreated, pawn, kInvalidEntity);
    expectEvent(EWorldEvent::kCreated, bot, kInvalidEntity);
    expectEvent(EWorldEvent::kCreated, player, kInvalidEntity);
    expectEvent(EWorldEvent::kPossessed, pawn, bot);
    EXPECT_FALSE(world->nextEvent().has_value());

    const EntityId_t hat = world->create();
    ASSERT_TRUE(world->setParent(hat, pawn, EReparent::kKeepLocal));
    ASSERT_TRUE(world->possess(player, pawn));  // take over
    world->unpossess(player);                   // back to the bot
    ASSERT_TRUE(world->destroy(hat, EDestroyChildren::kDestroy));

    expectEvent(EWorldEvent::kCreated, hat, kInvalidEntity);
    expectEvent(EWorldEvent::kParentChanged, hat, pawn);
    expectEvent(EWorldEvent::kReleased, pawn, bot);
    expectEvent(EWorldEvent::kPossessed, pawn, player);
    expectEvent(EWorldEvent::kReleased, pawn, player);
    expectEvent(EWorldEvent::kPossessed, pawn, bot);
    expectEvent(EWorldEvent::kDestroyed, hat, kInvalidEntity);
    EXPECT_FALSE(world->nextEvent().has_value());
}

TEST_F(World, TwoWorldsAreIndependent) {
    IWorld* other = factory->createWorld();
    ASSERT_NE(other, nullptr);
    EXPECT_NE(other, world);
    EXPECT_EQ(other->count(), 0u);
    EXPECT_FALSE(other->nextEvent().has_value());

    const EntityId_t entity = other->create();  // may have the same value as `pawn`: handles belong to one world
    other->setName(entity, "elsewhere");
    EXPECT_EQ(other->count(), 1u);
    EXPECT_EQ(world->count(), 3u);
    EXPECT_EQ(world->name(pawn), "");
    EXPECT_EQ(world->controllerOf(pawn), bot);
    factory->destroyWorld(other);
    EXPECT_EQ(world->count(), 3u);
}

}  // namespace
