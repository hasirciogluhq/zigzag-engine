#include "engine/physics/physics_system.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/physics/physics_factory.hpp"

namespace zigzag {
namespace {

bool within(uint32_t value, uint32_t limit) { return value > 0 && value <= limit; }

}  // namespace

IPhysics* CPhysicsFactory::createWorld(const PhysicsWorldDesc_t& desc) {
    if (!within(desc.maxBodies, JPH::PhysicsSystem::cMaxBodiesLimit) ||
        !within(desc.maxBodyPairs, JPH::PhysicsSystem::cMaxBodyPairsLimit) ||
        !within(desc.maxContacts, JPH::PhysicsSystem::cMaxContactConstraintsLimit)) {
        ZIGZAG_LOG_ERROR("physics", "createWorld: a limit is 0 or too large");
        return nullptr;
    }
    m_worlds.push_back(std::make_unique<CPhysicsSystem>(desc));
    return m_worlds.back().get();
}

void CPhysicsFactory::destroyWorld(IPhysics* world) {
    std::erase_if(m_worlds, [world](const std::unique_ptr<IPhysics>& owned) { return owned.get() == world; });
}

}  // namespace zigzag
