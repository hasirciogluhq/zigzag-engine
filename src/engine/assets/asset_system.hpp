#pragma once

#include "engine/assets/api.hpp"
#include "engine/interface/i_assets.hpp"

#include <unordered_map>

namespace zigzag {

// A class because it holds caches. Interface: IAssets (Assets001). Main thread only: jobs never touch the caches,
// their results are added on the main thread.
class ASSETS_API CAssetSystem final : public IAssets {
public:
    [[nodiscard]] std::expected<std::shared_ptr<const MeshData_t>, std::string> loadMesh(const std::string& path) override;
    [[nodiscard]] std::expected<std::shared_ptr<const anim::SkinnedModel_t>, std::string> loadSkinned(const std::string& path) override;

    [[nodiscard]] ImageResult_t loadImage(const std::string& path) override;
    void loadImageAsync(const std::string& path, ImageDoneFn done, void* user) override;
    [[nodiscard]] AtlasResult_t loadAtlas(const std::string& path) override;
    void loadAtlasAsync(const std::string& path, AtlasDoneFn done, void* user) override;
    [[nodiscard]] TilemapResult_t loadTilemap(const std::string& path) override;
    void loadTilemapAsync(const std::string& path, TilemapDoneFn done, void* user) override;

private:
    // Put freshly loaded data into the caches. If another load of the same path finished first, its object wins,
    // so one path always gives one pointer. Images inside atlases and tilemaps are swapped for cached ones.
    [[nodiscard]] std::shared_ptr<const Image_t> adoptImage(std::shared_ptr<const Image_t> image);
    [[nodiscard]] std::shared_ptr<const Atlas_t> adoptAtlas(Atlas_t&& atlas);
    [[nodiscard]] std::shared_ptr<const Tilemap_t> adoptTilemap(Tilemap_t&& map);

    std::unordered_map<std::string, std::shared_ptr<const MeshData_t>> m_meshes;
    std::unordered_map<std::string, std::shared_ptr<const anim::SkinnedModel_t>> m_skinned;
    std::unordered_map<std::string, std::shared_ptr<const Image_t>> m_images;
    std::unordered_map<std::string, std::shared_ptr<const Atlas_t>> m_atlases;
    std::unordered_map<std::string, std::shared_ptr<const Tilemap_t>> m_tilemaps;
};

}  // namespace zigzag
