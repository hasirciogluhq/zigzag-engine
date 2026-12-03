#pragma once

#include "engine/core/anim/skinned_model.hpp"
#include "engine/core/data2d.hpp"
#include "engine/core/types.hpp"

#include <expected>
#include <memory>
#include <string>

namespace zigzag {

using ImageResult_t = std::expected<std::shared_ptr<const Image_t>, std::string>;
using AtlasResult_t = std::expected<std::shared_ptr<const Atlas_t>, std::string>;
using TilemapResult_t = std::expected<std::shared_ptr<const Tilemap_t>, std::string>;

// The end of an async load, on the main thread (inside IThreads::pumpMain()).
using ImageDoneFn = void (*)(const ImageResult_t& result, void* user);
using AtlasDoneFn = void (*)(const AtlasResult_t& result, void* user);
using TilemapDoneFn = void (*)(const TilemapResult_t& result, void* user);

// assets.dll interface. Paths are relative to the assets/ folder: "models/spot.glb". Every file is read through
// files.dll. Called from the main thread.
// The same path is loaded once; after that the shared pointer is returned. Failures are not cached.
//
// 2D (data types: engine/core/data2d.hpp):
//   loadImage    PNG / JPG / BMP / TGA ... (stb_image) -> RGBA8
//   loadAtlas    Aseprite JSON (hash or array frames, frameTags -> clips, slices) or TexturePacker JSON
//                (hash or array); the sheet image is loaded too (and shared with loadImage)
//   loadTilemap  Tiled .tmj (orthogonal, isometric, staggered, hexagonal; finite maps), external .tsj tilesets,
//                tileset images loaded. Compressed layer data (zlib / gzip / zstd) is refused with an error.
// The *Async forms read and decode in a threads.dll job; done(result, user) runs on the main thread inside
// pumpMain(), also for a cached asset and for a failure (only without threads.dll does it run at once, inside the
// call). The module must stay loaded until every pending done() has run.
class IAssets {
public:
    virtual ~IAssets() = default;
    [[nodiscard]] virtual std::expected<std::shared_ptr<const MeshData_t>, std::string> loadMesh(const std::string& path) = 0;
    // Skinned model (gltf, fbx...): mesh + skeleton + animation clips.
    [[nodiscard]] virtual std::expected<std::shared_ptr<const anim::SkinnedModel_t>, std::string> loadSkinned(const std::string& path) = 0;

    [[nodiscard]] virtual ImageResult_t loadImage(const std::string& path) = 0;
    virtual void loadImageAsync(const std::string& path, ImageDoneFn done, void* user) = 0;
    [[nodiscard]] virtual AtlasResult_t loadAtlas(const std::string& path) = 0;
    virtual void loadAtlasAsync(const std::string& path, AtlasDoneFn done, void* user) = 0;
    [[nodiscard]] virtual TilemapResult_t loadTilemap(const std::string& path) = 0;
    virtual void loadTilemapAsync(const std::string& path, TilemapDoneFn done, void* user) = 0;
};

inline constexpr char kAssetsInterface[] = "Assets001";

}  // namespace zigzag
