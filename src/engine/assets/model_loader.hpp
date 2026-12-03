#pragma once

#include "engine/core/types.hpp"

#include <expected>
#include <string>

namespace Assimp {
class Importer;
}
struct aiScene;

namespace zigzag::model_loader {

// Reads a model asset through files.dll (it may sit in a pack, so there is no real path) and hands the bytes to
// Assimp, with the file extension as the format hint. The scene belongs to the importer. Formats that pull in
// other files by themselves (.gltf with external .bin buffers, .obj with .mtl) do not find them: use .glb.
[[nodiscard]] std::expected<const aiScene*, std::string> readScene(Assimp::Importer& importer, const std::string& path, unsigned flags);

// Merges a model asset (glb, fbx...) into a single mesh using Assimp. path is relative to assets/.
[[nodiscard]] std::expected<MeshData_t, std::string> load(const std::string& path);

}  // namespace zigzag::model_loader
