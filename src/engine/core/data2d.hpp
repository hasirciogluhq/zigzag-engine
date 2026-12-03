#pragma once

#include "engine/core/anim/skinned_model.hpp"
#include "engine/core/math2d.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

// 2D asset data: images, sprite atlases, tilemaps. Data only (like anim/skinned_model.hpp): assets.dll fills these
// (IAssets::loadImage / loadAtlas / loadTilemap), renderers and games read them without loading assets.dll.
//
// Pixel coordinates in this file are IMAGE pixels: origin at the top-left of the image or sprite, x right, y down.
// Paths are relative to the assets/ root ("2d/hero.png"), already resolved against the file that named them.
namespace zigzag {

// A decoded image: RGBA8, 4 bytes per pixel, rows top to bottom, straight (not premultiplied) alpha, sRGB colour.
struct Image_t {
    std::string path;     // where it was loaded from (the cache key)
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> pixels;  // width * height * 4
};

// A rectangle in image pixels (top-left origin, y down).
struct PixelRect_t {
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
};

// Widths of the four borders of a nine-slice, in pixels. The middle stretches, the corners never do.
struct NineSlice_t {
    int32_t left = 0;
    int32_t top = 0;
    int32_t right = 0;
    int32_t bottom = 0;
};

// --- sprite atlases (Aseprite / TexturePacker JSON) ---

// One picture in the sheet. Trimming: the packer cut away transparent edges; the sprite as drawn is sourceSize, and
// the stored pixels (rect) belong at offset inside it. Untrimmed: offset = 0, sourceSize = rect size.
struct AtlasFrame_t {
    std::string name;            // the JSON key / "filename" ("hero 0.aseprite", "coin.png")
    PixelRect_t rect;            // where the pixels are in the sheet, as stored (w and h swapped when rotated)
    bool rotated = false;        // TexturePacker: stored turned 90 degrees clockwise; turn back when drawing
    glm::ivec2 sourceSize{0};    // the untrimmed sprite size in pixels
    glm::ivec2 offset{0};        // where rect's top-left lies inside the untrimmed sprite
    glm::vec2 pivot{0.5f, 0.5f}; // normalized in sourceSize, (0, 0) = top-left; 0.5, 0.5 when the file has none
    float duration = 0.1f;       // seconds (Aseprite frame duration; 0.1 when the file has none)
};

// One key of an Aseprite slice: valid from frame on, until the next key's frame.
struct AtlasSliceKey_t {
    int32_t frame = 0;           // index into Atlas_t::frames
    PixelRect_t bounds;          // inside the untrimmed sprite (sourceSize space), not the sheet
    bool hasNineSlice = false;
    NineSlice_t nineSlice;       // from Aseprite's "center" rect: bounds minus centre on each side
    bool hasPivot = false;
    glm::ivec2 pivot{0};         // pixels, relative to bounds' top-left
};

// A named region of the sprite (Aseprite slices): hit boxes, nine-slice panels, pivots.
struct AtlasSlice_t {
    std::string name;
    std::string data;            // Aseprite user data text, "" when none
    std::vector<AtlasSliceKey_t> keys;  // sorted by frame; at least one
};

struct Atlas_t {
    std::string path;                     // the JSON file
    std::string imagePath;                // the sheet ("meta.image" resolved next to the JSON)
    std::shared_ptr<const Image_t> image; // the decoded sheet (shared with loadImage(imagePath))
    std::vector<AtlasFrame_t> frames;     // in file order; Frame_t::image and slice keys index this
    std::vector<AtlasSlice_t> slices;     // Aseprite slices; empty otherwise
    // Aseprite frameTags, one clip per tag, Frame_t::image indexing frames. Directions: forward -> frames in
    // order, kLoop; reverse -> frames reversed, kLoop; pingpong -> kPingPong; pingpong_reverse -> reversed,
    // kPingPong. A tag with "repeat": "1" is kOnce. Durations in seconds. Empty for TexturePacker.
    std::vector<anim::FrameClip_t> clips;
};

// --- tilemaps (Tiled .tmj / .tsj) ---

enum class EPropertyType : uint8_t { kString, kInt, kFloat, kBool, kColor, kFile, kObject, kClass };

// A Tiled custom property. text holds the value as text in every case ("12", "0.5", "true", "#ff00ff00", a
// resolved file path, an object id; a class property's members as JSON); number holds int / float / bool (1 or 0)
// / object values as a number, 0 otherwise.
struct Property_t {
    std::string name;
    EPropertyType type = EPropertyType::kString;
    std::string text;
    double number = 0.0;
};

// One cell of a tile layer, or the tile of a tile object. gid 0: empty.
struct TileCell_t {
    uint32_t gid = 0;            // Tiled global id with the flip bits removed
    int32_t tileset = -1;        // index into Tilemap_t::tilesets, -1 when empty
    int32_t tile = -1;           // local tile id inside that tileset, -1 when empty
    bool flipX = false;          // mirrored horizontally
    bool flipY = false;          // mirrored vertically
    bool flipDiagonal = false;   // x and y swapped (applied before flipX / flipY; with them gives 90 degree turns)
    bool rotateHex120 = false;   // hexagonal maps only: turned 120 degrees
};

// One frame of an animated tile.
struct TileFrame_t {
    int32_t tile = 0;            // local tile id in the same tileset
    float duration = 0.1f;       // seconds
};

enum class EObjectShape : uint8_t { kRect, kEllipse, kPoint, kPolygon, kPolyline, kTile, kText };

// An object of an object layer (or of a tile's collision shapes). Coordinates are Tiled's: map pixels, y down;
// in isometric maps Tiled stores object positions in its own projected space (see docs/2d.md).
struct MapObject_t {
    int32_t id = 0;
    std::string name;
    std::string type;            // Tiled "type" / "class"
    EObjectShape shape = EObjectShape::kRect;
    glm::vec2 position{0.0f};    // top-left for rects and ellipses; bottom-left for tile objects (Tiled's rule)
    glm::vec2 size{0.0f};        // 0 for points, polygons and polylines
    float rotation = 0.0f;       // degrees, clockwise, around position
    bool visible = true;
    std::vector<glm::vec2> points;  // kPolygon / kPolyline: relative to position
    TileCell_t tile;             // kTile
    std::string text;            // kText
    std::vector<Property_t> properties;
};

// Per-tile data from a tileset; only tiles that have any are listed.
struct TilesetTile_t {
    int32_t id = 0;              // local tile id
    std::string type;            // Tiled "type" / "class"
    std::vector<Property_t> properties;
    std::vector<TileFrame_t> animation;     // empty: not animated
    // true when the tile has a bool property "collision" set to true, or collision shapes drawn in Tiled.
    bool collision = false;
    std::vector<MapObject_t> collisionShapes;  // Tiled's per-tile object group, relative to the tile's top-left
    // Image collection tilesets only: this tile's own picture (else empty; the tile is cut from Tileset_t::image).
    std::string imagePath;
    std::shared_ptr<const Image_t> image;
};

struct Tileset_t {
    std::string name;
    uint32_t firstGid = 1;       // gid of local tile 0 in this map
    std::string source;          // the .tsj file when external, "" when embedded in the map
    std::string imagePath;       // "" for an image collection tileset
    std::shared_ptr<const Image_t> image;
    glm::ivec2 tileSize{0};      // pixels
    int32_t tileCount = 0;
    int32_t columns = 0;         // tiles per row in the image
    int32_t margin = 0;          // pixels around the whole grid of tiles in the image
    int32_t spacing = 0;         // pixels between tiles
    glm::ivec2 tileOffset{0};    // pixels added when drawing every tile of this set
    std::vector<TilesetTile_t> tiles;  // sorted by id
};

// Where local tile id sits in its tileset's image (not for image collection tilesets).
[[nodiscard]] inline PixelRect_t tileImageRect(const Tileset_t& tileset, int32_t tile) {
    const int32_t columns = tileset.columns > 0 ? tileset.columns : 1;
    return {.x = tileset.margin + (tile % columns) * (tileset.tileSize.x + tileset.spacing),
            .y = tileset.margin + (tile / columns) * (tileset.tileSize.y + tileset.spacing),
            .width = tileset.tileSize.x,
            .height = tileset.tileSize.y};
}

enum class ELayerType : uint8_t { kTiles, kObjects, kImage };

// One layer. Group layers are flattened: their children appear in place, in draw order, with the group's offset,
// opacity, visibility and parallax already combined into theirs, and group naming the path ("world/props").
struct MapLayer_t {
    ELayerType type = ELayerType::kTiles;
    int32_t id = 0;
    std::string name;
    std::string group;           // "" at the top level, else the group names joined by '/'
    bool visible = true;
    float opacity = 1.0f;
    glm::vec2 offset{0.0f};      // pixels
    glm::vec2 parallax{1.0f};    // scroll factor relative to the camera (1 = moves with the map)
    glm::vec4 tint{1.0f};        // RGBA 0..1
    glm::ivec2 size{0};          // kTiles: width and height in tiles
    std::vector<TileCell_t> cells;     // kTiles: row-major, cells[y * size.x + x]
    std::vector<MapObject_t> objects;  // kObjects
    std::string imagePath;       // kImage (not loaded: call IAssets::loadImage)
    std::vector<Property_t> properties;
};

struct Tilemap_t {
    std::string path;            // the .tmj file
    math2d::Grid_t grid;         // orientation, tile size, hex settings: use with math2d::tileToWorld / worldToTile
    glm::ivec2 size{0};          // tiles
    glm::vec4 background{0.0f};  // RGBA 0..1; alpha 0 when the map sets none
    std::vector<Tileset_t> tilesets;   // sorted by firstGid
    std::vector<MapLayer_t> layers;    // draw order (first = bottom)
    std::vector<Property_t> properties;
};

}  // namespace zigzag
