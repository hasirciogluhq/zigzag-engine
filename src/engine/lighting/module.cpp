#include "engine/interface/create_interface.hpp"
#include "engine/lighting/system/lighting_system.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CLighting, ILighting, kLightingInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
