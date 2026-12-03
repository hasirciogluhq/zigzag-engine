#include "engine/interface/i_particles.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <glm/geometric.hpp>

namespace {

using namespace zigzag;

// particles.dll has one system for the process: every test starts from an empty one.
class Particles : public testing::Test {
protected:
    void SetUp() override {
        particles = e2e::interfaceOf<IParticles>("particles", kParticlesInterface);
        ASSERT_NE(particles, nullptr);
        particles->clear();
    }

    IParticles* particles = nullptr;
};

TEST_F(Particles, EmitAddsLiveParticlesAtTheOrigin) {
    particles->emit({1.0f, 2.0f, 3.0f}, {0.0f, 0.0f, 0.0f}, 1.0f);
    particles->emit({4.0f, 5.0f, 6.0f}, {0.0f, 0.0f, 0.0f}, 1.0f);
    ASSERT_EQ(particles->count(), 2u);
    EXPECT_EQ(particles->livePositions().front(), (glm::vec3{1.0f, 2.0f, 3.0f}));
}

TEST_F(Particles, UpdateMovesAndPullsThemDown) {
    particles->emit({0.0f, 10.0f, 0.0f}, {2.0f, 0.0f, 0.0f}, 5.0f);
    particles->update(0.5f);
    const glm::vec3 position = particles->livePositions().front();
    EXPECT_FLOAT_EQ(position.x, 1.0f);
    EXPECT_LT(position.y, 10.0f);  // gravity
    EXPECT_FLOAT_EQ(position.z, 0.0f);
}

TEST_F(Particles, ParticlesDieWhenTheirLifetimeEnds) {
    particles->emit({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 0.2f);
    particles->emit({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 1.0f);
    particles->update(0.5f);
    EXPECT_EQ(particles->count(), 1u);
    particles->update(0.6f);
    EXPECT_EQ(particles->count(), 0u);
    EXPECT_TRUE(particles->livePositions().empty());
}

TEST_F(Particles, ClearRemovesEverything) {
    particles->emit({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, 10.0f);
    particles->clear();
    EXPECT_EQ(particles->count(), 0u);
}

// --- 2D emitter mode (no GPU) ---

class Particles2D : public testing::Test {
protected:
    void SetUp() override {
        particles = e2e::interfaceOf<IParticles2D>("particles", kParticles2DInterface);
        ASSERT_NE(particles, nullptr);
        particles->setSeed(1);
        particles->clear();
    }

    IParticles2D* particles = nullptr;
};

TEST_F(Particles2D, EmitPutsCountParticlesAtThePosition) {
    particles->emit({.count = 5, .position = {3.0f, 4.0f}, .startSize = 2.0f, .startColor = {1.0f, 0.0f, 0.0f, 1.0f}});
    ASSERT_EQ(particles->count(), 5u);
    for (const ParticleSprite2D_t& sprite : particles->liveSprites()) {
        EXPECT_EQ(sprite.position, (glm::vec2{3.0f, 4.0f}));
        EXPECT_FLOAT_EQ(sprite.size, 2.0f);
        EXPECT_EQ(sprite.color, (glm::vec4{1.0f, 0.0f, 0.0f, 1.0f}));
    }
}

TEST_F(Particles2D, UpdateMovesWithVelocityGravityAndRotation) {
    particles->emit({.velocity = {2.0f, 0.0f}, .lifetime = 10.0f, .gravity = {0.0f, -10.0f}, .rotationSpeed = 1.0f});
    particles->update(0.5f);
    const ParticleSprite2D_t sprite = particles->liveSprites().front();
    EXPECT_FLOAT_EQ(sprite.position.x, 1.0f);
    EXPECT_FLOAT_EQ(sprite.position.y, -2.5f);  // velocity -5 after the step, times 0.5
    EXPECT_FLOAT_EQ(sprite.rotation, 0.5f);
}

TEST_F(Particles2D, SizeAndColorFollowTheLifetime) {
    particles->emit({.lifetime = 2.0f,
                     .startSize = 1.0f,
                     .endSize = 3.0f,
                     .startColor = {1.0f, 0.0f, 0.0f, 1.0f},
                     .endColor = {0.0f, 0.0f, 1.0f, 0.0f}});
    particles->update(1.0f);
    const ParticleSprite2D_t sprite = particles->liveSprites().front();
    EXPECT_FLOAT_EQ(sprite.size, 2.0f);
    EXPECT_FLOAT_EQ(sprite.color.r, 0.5f);
    EXPECT_FLOAT_EQ(sprite.color.b, 0.5f);
    EXPECT_FLOAT_EQ(sprite.color.a, 0.5f);
}

TEST_F(Particles2D, ParticlesDieAtTheEndOfTheirLifetime) {
    particles->emit({.lifetime = 0.2f});
    particles->emit({.lifetime = 1.0f});
    particles->update(0.5f);
    EXPECT_EQ(particles->count(), 1u);
    particles->update(0.6f);
    EXPECT_EQ(particles->count(), 0u);
}

TEST_F(Particles2D, SpreadStaysInsideTheConeAndKeepsTheSpeed) {
    particles->emit({.count = 100, .velocity = {1.0f, 0.0f}, .spread = 0.5f, .lifetime = 10.0f});
    particles->update(1.0f);
    for (const ParticleSprite2D_t& sprite : particles->liveSprites()) {
        EXPECT_NEAR(glm::length(sprite.position), 1.0f, 1e-4f);
        EXPECT_LE(std::abs(std::atan2(sprite.position.y, sprite.position.x)), 0.5f + 1e-4f);
    }
}

TEST_F(Particles2D, SameSeedGivesTheSameParticles) {
    const ParticleEmit2D_t burst{.count = 20, .velocity = {0.0f, 3.0f}, .spread = 1.0f, .speedJitter = 0.5f, .lifetime = 5.0f};
    particles->setSeed(42);
    particles->emit(burst);
    particles->update(0.25f);
    const std::vector<ParticleSprite2D_t> first = particles->liveSprites();
    particles->clear();  // back to seed 42
    particles->emit(burst);
    particles->update(0.25f);
    const std::vector<ParticleSprite2D_t> second = particles->liveSprites();
    ASSERT_EQ(first.size(), second.size());
    bool different = false;
    for (std::size_t i = 0; i < first.size(); ++i) {
        EXPECT_EQ(first[i].position, second[i].position);
        different = different || first[i].position != first[0].position;
    }
    EXPECT_TRUE(different);  // the spread really varies
}

}  // namespace
