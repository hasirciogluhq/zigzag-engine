#include "engine/particles/particle_system.hpp"

#include <algorithm>
#include <cmath>

namespace zigzag {
namespace {

constexpr float kParticleGravity = 9.8f;

}  // namespace

void CParticleSystem::emit(const glm::vec3& origin, const glm::vec3& velocity, float lifetime) {
    m_particles.push_back(Particle_t{
        .position = origin,
        .velocity = velocity,
        .lifeLeft = lifetime,
    });
}

void CParticleSystem::update(float dt) {
    for (auto& particle : m_particles) {
        particle.velocity.y -= kParticleGravity * dt;
        particle.position += particle.velocity * dt;
        particle.lifeLeft -= dt;
    }
    std::erase_if(m_particles, [](const Particle_t& particle) { return particle.lifeLeft <= 0.0f; });
}

void CParticleSystem::clear() {
    m_particles.clear();
}

std::size_t CParticleSystem::count() const {
    return m_particles.size();
}

std::vector<glm::vec3> CParticleSystem::livePositions() const {
    std::vector<glm::vec3> positions;
    positions.reserve(m_particles.size());
    for (const auto& particle : m_particles) {
        positions.push_back(particle.position);
    }
    return positions;
}

const std::vector<Particle_t>& CParticleSystem::particles() const {
    return m_particles;
}

// --- 2D ---

void CParticleSystem2D::emit(const ParticleEmit2D_t& desc) {
    if (desc.lifetime <= 0.0f) {
        return;
    }
    for (uint32_t i = 0; i < desc.count; ++i) {
        const float angle = (random() * 2.0f - 1.0f) * desc.spread;
        const float speed = 1.0f + (random() * 2.0f - 1.0f) * desc.speedJitter;
        const float c = std::cos(angle);
        const float s = std::sin(angle);
        const glm::vec2 velocity = glm::vec2{c * desc.velocity.x - s * desc.velocity.y, s * desc.velocity.x + c * desc.velocity.y} * speed;
        m_particles.push_back(Particle2D_t{.position = desc.position,
                                           .velocity = velocity,
                                           .gravity = desc.gravity,
                                           .lifetime = desc.lifetime,
                                           .startSize = desc.startSize,
                                           .endSize = desc.endSize,
                                           .startColor = desc.startColor,
                                           .endColor = desc.endColor,
                                           .rotation = desc.rotation,
                                           .rotationSpeed = desc.rotationSpeed});
    }
}

void CParticleSystem2D::update(float dt) {
    for (Particle2D_t& particle : m_particles) {
        particle.velocity += particle.gravity * dt;
        particle.position += particle.velocity * dt;
        particle.rotation += particle.rotationSpeed * dt;
        particle.age += dt;
    }
    std::erase_if(m_particles, [](const Particle2D_t& particle) { return particle.age >= particle.lifetime; });
}

void CParticleSystem2D::clear() {
    m_particles.clear();
    m_state = m_seed;
}

void CParticleSystem2D::setSeed(uint32_t seed) {
    m_seed = seed == 0 ? 1 : seed;  // xorshift never leaves 0
    m_state = m_seed;
}

std::size_t CParticleSystem2D::count() const {
    return m_particles.size();
}

std::vector<ParticleSprite2D_t> CParticleSystem2D::liveSprites() const {
    std::vector<ParticleSprite2D_t> sprites;
    sprites.reserve(m_particles.size());
    for (const Particle2D_t& particle : m_particles) {
        const float t = std::clamp(particle.age / particle.lifetime, 0.0f, 1.0f);
        sprites.push_back({.position = particle.position,
                           .size = particle.startSize + (particle.endSize - particle.startSize) * t,
                           .rotation = particle.rotation,
                           .color = particle.startColor + (particle.endColor - particle.startColor) * t});
    }
    return sprites;
}

// xorshift32: small, fast and the same on every platform.
float CParticleSystem2D::random() {
    m_state ^= m_state << 13;
    m_state ^= m_state >> 17;
    m_state ^= m_state << 5;
    return static_cast<float>(m_state >> 8) / 16777216.0f;
}

}  // namespace zigzag
