#include "engine/interface/create_interface.hpp"
#include "engine/physics/physics_factory.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CPhysicsFactory, IPhysicsFactory, kPhysicsFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
