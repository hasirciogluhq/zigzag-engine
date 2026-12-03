#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

// particles.dll interface.
class IParticles {
public:
    virtual ~IParticles() = default;
    virtual void emit(const glm::vec3& origin, const glm::vec3& velocity, float lifetime) = 0;
    virtual void update(float dt) = 0;
    virtual void clear() = 0;
    [[nodiscard]] virtual std::size_t count() const = 0;
    // Positions of the live particles, for drawing.
    [[nodiscard]] virtual std::vector<glm::vec3> livePositions() const = 0;
};

inline constexpr char kParticlesInterface[] = "Particles001";

// --- 2D emitter mode ---

// One burst of 2D particles. Every particle starts at position with velocity turned by a random angle in
// [-spread, spread] and its speed scaled by a random factor in [1 - speedJitter, 1 + speedJitter].
struct ParticleEmit2D_t {
    uint32_t count = 1;
    glm::vec2 position{0.0f};
    glm::vec2 velocity{0.0f};   // world units per second
    float spread = 0.0f;        // radians
    float speedJitter = 0.0f;   // 0..1
    float lifetime = 1.0f;      // seconds
    float startSize = 1.0f;     // world units; linear to endSize over the lifetime
    float endSize = 1.0f;
    glm::vec4 startColor{1.0f}; // linear to endColor over the lifetime
    glm::vec4 endColor{1.0f};
    glm::vec2 gravity{0.0f};    // acceleration, world units per second squared
    float rotation = 0.0f;      // radians at birth
    float rotationSpeed = 0.0f; // radians per second
};

// A live particle as plain data, ready to become a sprite (IRenderer2D::submitSprites: position, scale = size,
// rotation, color). particles.dll knows no renderer.
struct ParticleSprite2D_t {
    glm::vec2 position{0.0f};
    float size = 1.0f;
    float rotation = 0.0f;
    glm::vec4 color{1.0f};
};

// One 2D particle pool per process. Deterministic: the random angles and speeds come from a generator seeded by
// setSeed (1 by default) and restarted by clear(), so one sequence of calls always gives the same particles.
class IParticles2D {
public:
    virtual ~IParticles2D() = default;
    virtual void emit(const ParticleEmit2D_t& desc) = 0;
    // Moves (semi-implicit Euler: velocity += gravity * dt, then position += velocity * dt), turns, ages and drops
    // particles whose lifetime is over.
    virtual void update(float dt) = 0;
    virtual void clear() = 0;  // every particle gone, the generator back at the seed
    virtual void setSeed(uint32_t seed) = 0;  // also restarts the generator
    [[nodiscard]] virtual std::size_t count() const = 0;
    // In emission order.
    [[nodiscard]] virtual std::vector<ParticleSprite2D_t> liveSprites() const = 0;
};

inline constexpr char kParticles2DInterface[] = "Particles2D001";

}  // namespace zigzag
