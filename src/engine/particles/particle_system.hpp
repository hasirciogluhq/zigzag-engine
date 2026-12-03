#pragma once

#include "engine/interface/i_particles.hpp"
#include "engine/particles/api.hpp"

#include <cstdint>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

struct Particle_t {
    glm::vec3 position{0.0f};
    glm::vec3 velocity{0.0f};
    float lifeLeft = 0.0f;
};

// CPU-side particle simulation. Interface: IParticles (Particles001).
class PARTICLES_API CParticleSystem final : public IParticles {
public:
    void emit(const glm::vec3& origin, const glm::vec3& velocity, float lifetime) override;
    void update(float dt) override;
    void clear() override;
    [[nodiscard]] std::size_t count() const override;
    [[nodiscard]] std::vector<glm::vec3> livePositions() const override;

    [[nodiscard]] const std::vector<Particle_t>& particles() const;

private:
    std::vector<Particle_t> m_particles;
};

struct Particle2D_t {
    glm::vec2 position{0.0f};
    glm::vec2 velocity{0.0f};
    glm::vec2 gravity{0.0f};
    float age = 0.0f;
    float lifetime = 1.0f;
    float startSize = 1.0f;
    float endSize = 1.0f;
    glm::vec4 startColor{1.0f};
    glm::vec4 endColor{1.0f};
    float rotation = 0.0f;
    float rotationSpeed = 0.0f;
};

// The 2D emitter mode. Interface: IParticles2D (Particles2D001).
class PARTICLES_API CParticleSystem2D final : public IParticles2D {
public:
    void emit(const ParticleEmit2D_t& desc) override;
    void update(float dt) override;
    void clear() override;
    void setSeed(uint32_t seed) override;
    [[nodiscard]] std::size_t count() const override;
    [[nodiscard]] std::vector<ParticleSprite2D_t> liveSprites() const override;

private:
    [[nodiscard]] float random();  // [0, 1)

    std::vector<Particle2D_t> m_particles;
    uint32_t m_seed = 1;
    uint32_t m_state = 1;
};

}  // namespace zigzag
