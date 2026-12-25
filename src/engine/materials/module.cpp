#include "engine/interface/create_interface.hpp"
#include "engine/materials/system/material_system.hpp"

namespace zigzag {

ZIGZAG_EXPOSE_INTERFACE(CMaterialSystem, IMaterials, kMaterialsInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
