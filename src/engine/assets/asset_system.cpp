#include "engine/assets/asset_system.hpp"

#include "engine/assets/loader2d.hpp"
#include "engine/assets/model_loader.hpp"
#include "engine/assets/skinned_loader.hpp"
#include "engine/interface/i_threads.hpp"

#include <optional>
#include <type_traits>

namespace zigzag {

namespace {

// An image decoded in a job, not yet in the cache.
ImageResult_t decodeFresh(const std::string& path) {
    auto image = loader2d::loadImage(path);
    if (!image) {
        return std::unexpected(image.error());
    }
    return std::make_shared<const Image_t>(std::move(*image));
}

// A result that is already known, handed out on the main thread like any other async result.
template <typename Result>
void deliverLater(Result result, void (*done)(const Result&, void*), void* user) {
    threading::onMain([result = std::move(result), done, user] { done(result, user); });
}

// load() in a job; on the main thread finish(loaded data) -> the cached pointer, then done(result, user).
template <typename Result, typename Load, typename Finish>
void loadInJob(Load load, Finish finish, void (*done)(const Result&, void*), void* user) {
    using Loaded = std::invoke_result_t<Load&>;
    auto box = std::make_shared<std::optional<Loaded>>();
    threading::runThen([load = std::move(load), box]() mutable { box->emplace(load()); },
                       [finish = std::move(finish), box, done, user]() mutable {
                           Loaded& loaded = **box;
                           const Result result = loaded ? Result{finish(std::move(*loaded))} : Result{std::unexpected(loaded.error())};
                           done(result, user);
                       });
}

}  // namespace

std::expected<std::shared_ptr<const MeshData_t>, std::string> CAssetSystem::loadMesh(const std::string& path) {
    if (const auto it = m_meshes.find(path); it != m_meshes.end()) {
        return it->second;
    }
    auto loaded = model_loader::load(path);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    auto mesh = std::make_shared<const MeshData_t>(std::move(*loaded));
    m_meshes.emplace(path, mesh);
    return mesh;
}

std::expected<std::shared_ptr<const anim::SkinnedModel_t>, std::string> CAssetSystem::loadSkinned(const std::string& path) {
    if (const auto it = m_skinned.find(path); it != m_skinned.end()) {
        return it->second;
    }
    auto loaded = model_loader::loadSkinned(path);
    if (!loaded) {
        return std::unexpected(loaded.error());
    }
    auto model = std::make_shared<const anim::SkinnedModel_t>(std::move(*loaded));
    m_skinned.emplace(path, model);
    return model;
}

// --- images ---

ImageResult_t CAssetSystem::loadImage(const std::string& path) {
    if (const auto it = m_images.find(path); it != m_images.end()) {
        return it->second;
    }
    ImageResult_t image = decodeFresh(path);
    if (!image) {
        return image;
    }
    return adoptImage(std::move(*image));
}

void CAssetSystem::loadImageAsync(const std::string& path, ImageDoneFn done, void* user) {
    if (const auto it = m_images.find(path); it != m_images.end()) {
        deliverLater<ImageResult_t>(it->second, done, user);
        return;
    }
    // decodeFresh already gives the shared pointer; the main-thread step only adopts it.
    loadInJob([path] { return decodeFresh(path); }, [this](std::shared_ptr<const Image_t> image) { return adoptImage(std::move(image)); },
              done, user);
}

// --- atlases ---

AtlasResult_t CAssetSystem::loadAtlas(const std::string& path) {
    if (const auto it = m_atlases.find(path); it != m_atlases.end()) {
        return it->second;
    }
    auto atlas = loader2d::loadAtlas(path, [this](const std::string& image) { return loadImage(image); });
    if (!atlas) {
        return std::unexpected(atlas.error());
    }
    return adoptAtlas(std::move(*atlas));
}

void CAssetSystem::loadAtlasAsync(const std::string& path, AtlasDoneFn done, void* user) {
    if (const auto it = m_atlases.find(path); it != m_atlases.end()) {
        deliverLater<AtlasResult_t>(it->second, done, user);
        return;
    }
    loadInJob([path] { return loader2d::loadAtlas(path, &decodeFresh); }, [this](Atlas_t&& atlas) { return adoptAtlas(std::move(atlas)); },
              done, user);
}

// --- tilemaps ---

TilemapResult_t CAssetSystem::loadTilemap(const std::string& path) {
    if (const auto it = m_tilemaps.find(path); it != m_tilemaps.end()) {
        return it->second;
    }
    auto map = loader2d::loadTilemap(path, [this](const std::string& image) { return loadImage(image); });
    if (!map) {
        return std::unexpected(map.error());
    }
    return adoptTilemap(std::move(*map));
}

void CAssetSystem::loadTilemapAsync(const std::string& path, TilemapDoneFn done, void* user) {
    if (const auto it = m_tilemaps.find(path); it != m_tilemaps.end()) {
        deliverLater<TilemapResult_t>(it->second, done, user);
        return;
    }
    loadInJob([path] { return loader2d::loadTilemap(path, &decodeFresh); }, [this](Tilemap_t&& map) { return adoptTilemap(std::move(map)); },
              done, user);
}

// --- caches ---

std::shared_ptr<const Image_t> CAssetSystem::adoptImage(std::shared_ptr<const Image_t> image) {
    if (image == nullptr) {
        return image;
    }
    return m_images.try_emplace(image->path, image).first->second;
}

std::shared_ptr<const Atlas_t> CAssetSystem::adoptAtlas(Atlas_t&& atlas) {
    if (const auto it = m_atlases.find(atlas.path); it != m_atlases.end()) {
        return it->second;
    }
    atlas.image = adoptImage(std::move(atlas.image));
    auto shared = std::make_shared<const Atlas_t>(std::move(atlas));
    m_atlases.emplace(shared->path, shared);
    return shared;
}

std::shared_ptr<const Tilemap_t> CAssetSystem::adoptTilemap(Tilemap_t&& map) {
    if (const auto it = m_tilemaps.find(map.path); it != m_tilemaps.end()) {
        return it->second;
    }
    for (Tileset_t& tileset : map.tilesets) {
        tileset.image = adoptImage(std::move(tileset.image));
        for (TilesetTile_t& tile : tileset.tiles) {
            tile.image = adoptImage(std::move(tile.image));
        }
    }
    auto shared = std::make_shared<const Tilemap_t>(std::move(map));
    m_tilemaps.emplace(shared->path, shared);
    return shared;
}

}  // namespace zigzag
