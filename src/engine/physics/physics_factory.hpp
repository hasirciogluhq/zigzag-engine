#pragma once

#include "engine/interface/i_physics.hpp"

#include <memory>
#include <vector>

namespace zigzag {

// Interface: IPhysicsFactory (PhysicsFactory001). Owns every world it created.
class CPhysicsFactory final : public IPhysicsFactory {
public:
    [[nodiscard]] IPhysics* createWorld(const PhysicsWorldDesc_t& desc) override;
    void destroyWorld(IPhysics* world) override;

private:
    std::vector<std::unique_ptr<IPhysics>> m_worlds;
};

}  // namespace zigzag
