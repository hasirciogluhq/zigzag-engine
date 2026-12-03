#pragma once

#include "engine/core/data2d.hpp"
#include "engine/interface/i_assets.hpp"

#include <expected>
#include <functional>
#include <string>

// 2D file formats -> data2d.hpp types. Pure apart from reading through files.dll: safe to call from a job.
namespace zigzag::loader2d {

// Gives the image a file names (the asset system passes its cache, a job a plain decode).
using ImageLoadFn = std::function<ImageResult_t(const std::string& path)>;

// Any format stb_image reads -> RGBA8.
[[nodiscard]] std::expected<Image_t, std::string> loadImage(const std::string& path);
// Aseprite or TexturePacker JSON, hash or array frames; the sheet through image().
[[nodiscard]] std::expected<Atlas_t, std::string> loadAtlas(const std::string& path, const ImageLoadFn& image);
// Tiled .tmj with embedded or external (.tsj) tilesets; tileset images through image().
[[nodiscard]] std::expected<Tilemap_t, std::string> loadTilemap(const std::string& path, const ImageLoadFn& image);

// "2d/maps/level.tmj" + "../tiles.png" -> "2d/tiles.png". Error when the result would leave the assets root.
[[nodiscard]] std::expected<std::string, std::string> resolvePath(const std::string& from, const std::string& relative);

}  // namespace zigzag::loader2d
