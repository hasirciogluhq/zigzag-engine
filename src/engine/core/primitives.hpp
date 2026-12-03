#pragma once

#include "engine/core/api.hpp"
#include "engine/core/types.hpp"

#include <string>

namespace zigzag {

// Meshes generated for tests and the skeleton. Assimp loading goes through CAssetSystem.
// Cube: centered at the origin, edge 1 (-0.5..0.5). Winding CCW (seen from outside).
[[nodiscard]] CORE_API MeshData_t makeBoxMesh(std::string name);

// Plane: y=0, x/z -halfExtent..halfExtent, normal +Y.
[[nodiscard]] CORE_API MeshData_t makePlaneMesh(std::string name, float halfExtent);

}  // namespace zigzag
