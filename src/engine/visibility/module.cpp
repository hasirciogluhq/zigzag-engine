#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_visibility.hpp"
#include "engine/visibility/visibility_world.hpp"

#include <memory>
#include <vector>

namespace zigzag {

// Interface: IVisibilityFactory (VisibilityFactory001). Owns every world it created.
class CVisibilityFactory final : public IVisibilityFactory {
public:
    [[nodiscard]] IVisibilityWorld* createWorld() override {
        m_worlds.push_back(std::make_unique<CVisibilityWorld>());
        return m_worlds.back().get();
    }

    void destroyWorld(IVisibilityWorld* world) override {
        std::erase_if(m_worlds, [world](const std::unique_ptr<CVisibilityWorld>& owned) { return owned.get() == world; });
    }

private:
    std::vector<std::unique_ptr<CVisibilityWorld>> m_worlds;
};

ZIGZAG_EXPOSE_INTERFACE(CVisibilityFactory, IVisibilityFactory, kVisibilityFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
