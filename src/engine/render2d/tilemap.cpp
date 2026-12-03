// Tilemaps: chunks of chunkSize x chunkSize tiles whose vertices are built once (in map pixels) and rebuilt only
// when one of their tiles changes; animated tiles only get new uvs.
#include "engine/render2d/renderer2d.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace zigzag {

namespace {

constexpr uint32_t kFlipX = 0x80000000u;  // Tiled's gid flags
constexpr uint32_t kFlipY = 0x40000000u;
constexpr uint32_t kFlipDiagonal = 0x20000000u;
constexpr uint32_t kRotateHex120 = 0x10000000u;
constexpr uint32_t kGidMask = 0x0FFFFFFFu;

// The tile shown by an animation at a time (seconds), looping.
[[nodiscard]] int32_t animationFrame(const std::vector<TileFrame_t>& frames, double time) {
    double total = 0.0;
    for (const TileFrame_t& frame : frames) {
        total += std::max(frame.duration, 0.0f);
    }
    if (total <= 0.0) {
        return frames.front().tile;
    }
    double t = std::fmod(std::max(time, 0.0), total);
    for (const TileFrame_t& frame : frames) {
        t -= frame.duration;
        if (t < 0.0) {
            return frame.tile;
        }
    }
    return frames.back().tile;
}

// Uvs at the displayed corners TL, TR, BR, BL. Tiled applies diagonal, then horizontal, then vertical flips to the
// picture, so a displayed corner reads the picture at the inverse: un-flip vertical and horizontal, then transpose.
[[nodiscard]] std::array<glm::vec2, 4> tileUvs(const Tileset_t& tileset, int32_t tile, const TileCell_t& cell) {
    const PixelRect_t r = tileImageRect(tileset, tile);
    const glm::vec2 imageSize{static_cast<float>(tileset.image->width), static_cast<float>(tileset.image->height)};
    const glm::vec2 origin{static_cast<float>(r.x), static_cast<float>(r.y)};
    const glm::vec2 size{static_cast<float>(r.width), static_cast<float>(r.height)};
    std::array<glm::vec2, 4> corners{glm::vec2{0.0f, 0.0f}, glm::vec2{1.0f, 0.0f}, glm::vec2{1.0f, 1.0f}, glm::vec2{0.0f, 1.0f}};
    for (glm::vec2& c : corners) {
        if (cell.flipX) {
            c.x = 1.0f - c.x;
        }
        if (cell.flipY) {
            c.y = 1.0f - c.y;
        }
        if (cell.flipDiagonal) {
            c = {c.y, c.x};
        }
        c = (origin + c * size) / imageSize;
    }
    return corners;
}

// Index into tileset.tiles of an animated tile, -1 when the tile is not animated.
[[nodiscard]] int32_t animatedTile(const Tileset_t& tileset, int32_t tile) {
    const auto found = std::lower_bound(tileset.tiles.begin(), tileset.tiles.end(), tile,
                                        [](const TilesetTile_t& data, int32_t id) { return data.id < id; });
    if (found == tileset.tiles.end() || found->id != tile || found->animation.empty()) {
        return -1;
    }
    return static_cast<int32_t>(found - tileset.tiles.begin());
}

}  // namespace

// Map pixels (Tiled: y down from the map's top-left) -> world: rows go down the screen in either y direction.
glm::mat3x2 CRenderer2D::mapMatrix(const TilemapDraw2D_t& draw, bool yDown) const {
    const float s = 1.0f / m_pixelsPerUnit;
    return {glm::vec2{s, 0.0f}, glm::vec2{0.0f, yDown ? s : -s}, draw.position};
}

void CRenderer2D::submitTilemap(Tilemap2DId_t map, const TilemapDraw2D_t& draw) {
    if (m_inFrame && m_maps.find(map.index, map.generation) != nullptr) {
        m_mapDraws.push_back({.map = map, .draw = draw});
        m_mapDrawSequence.push_back(m_sequence++);
    }
}

bool CRenderer2D::setTile(Tilemap2DId_t map, int32_t layer, int32_t x, int32_t y, uint32_t gid) {
    MapEntry_t* entry = m_maps.find(map.index, map.generation);
    if (entry == nullptr || layer < 0 || layer >= static_cast<int32_t>(entry->map.layers.size())) {
        return false;
    }
    MapLayer_t& mapLayer = entry->map.layers[layer];
    if (mapLayer.type != ELayerType::kTiles || x < 0 || y < 0 || x >= mapLayer.size.x || y >= mapLayer.size.y) {
        return false;
    }
    TileCell_t cell{.flipX = (gid & kFlipX) != 0,
                    .flipY = (gid & kFlipY) != 0,
                    .flipDiagonal = (gid & kFlipDiagonal) != 0,
                    .rotateHex120 = (gid & kRotateHex120) != 0};
    cell.gid = gid & kGidMask;
    if (cell.gid != 0) {
        for (int32_t i = static_cast<int32_t>(entry->map.tilesets.size()) - 1; i >= 0; --i) {
            const Tileset_t& tileset = entry->map.tilesets[i];
            if (tileset.firstGid <= cell.gid) {
                cell.tileset = i;
                cell.tile = static_cast<int32_t>(cell.gid - tileset.firstGid);
                break;
            }
        }
        const bool known = cell.tileset >= 0 && (entry->map.tilesets[cell.tileset].tileCount <= 0 ||
                                                  cell.tile < entry->map.tilesets[cell.tileset].tileCount);
        if (!known) {
            return false;
        }
    }
    mapLayer.cells[static_cast<std::size_t>(y) * mapLayer.size.x + x] = cell;
    LayerChunks_t& chunks = entry->layers[layer];
    chunks.chunks[static_cast<std::size_t>(y / m_chunkSize) * chunks.count.x + x / m_chunkSize].dirty = true;
    return true;
}

void CRenderer2D::rebuildChunk(MapEntry_t& entry, int32_t layerIndex, Chunk_t& chunk) {
    const Tilemap_t& map = entry.map;
    const MapLayer_t& layer = map.layers[layerIndex];
    chunk.vertices.clear();
    chunk.indices.clear();
    chunk.runs.clear();
    chunk.animated.clear();
    chunk.bounds = {.min = glm::vec2{std::numeric_limits<float>::max()}, .max = glm::vec2{std::numeric_limits<float>::lowest()}};
    chunk.dirty = false;

    const uint32_t color = packColor(layer.tint * glm::vec4{1.0f, 1.0f, 1.0f, layer.opacity});
    const glm::ivec2 end = glm::min(chunk.firstTile + m_chunkSize, layer.size);
    for (int32_t y = chunk.firstTile.y; y < end.y; ++y) {
        for (int32_t x = chunk.firstTile.x; x < end.x; ++x) {
            const TileCell_t& cell = layer.cells[static_cast<std::size_t>(y) * layer.size.x + x];
            if (cell.gid == 0 || cell.tileset < 0 || cell.tileset >= static_cast<int32_t>(map.tilesets.size())) {
                continue;
            }
            const Tileset_t& tileset = map.tilesets[cell.tileset];
            const Draw2DTexture_t texture = entry.tilesetTextures[cell.tileset];
            if (texture == kNoDraw2DTexture || tileset.image == nullptr) {
                continue;  // image collection tilesets are not drawn
            }
            const int32_t animated = animatedTile(tileset, cell.tile);
            const int32_t shown = animated >= 0 ? animationFrame(tileset.tiles[animated].animation, m_time) : cell.tile;

            if (chunk.runs.empty() || chunk.runs.back().texture != texture) {
                chunk.runs.push_back({.texture = texture,
                                      .firstVertex = static_cast<uint32_t>(chunk.vertices.size()),
                                      .firstIndex = static_cast<uint32_t>(chunk.indices.size())});
            }
            Run_t& run = chunk.runs.back();
            if (animated >= 0) {
                chunk.animated.push_back({.firstVertex = static_cast<uint32_t>(chunk.vertices.size()),
                                          .tileset = cell.tileset,
                                          .tileData = animated,
                                          .cell = cell});
            }

            // Tiled puts a tile's picture on the bottom of its cell: left-aligned in orthogonal and hex maps,
            // centred in isometric ones.
            const glm::vec2 cellCenter = math2d::tileToWorld(map.grid, {x, y});
            const glm::vec2 picture{tileset.tileSize};
            const float left = map.grid.type == math2d::EGrid::kIsometric ? cellCenter.x - picture.x * 0.5f
                                                                          : cellCenter.x - map.grid.tileSize.x * 0.5f;
            const float bottom = cellCenter.y + map.grid.tileSize.y * 0.5f;
            const glm::vec2 p0 = glm::vec2{left, bottom - picture.y} + glm::vec2{tileset.tileOffset} + layer.offset;
            const glm::vec2 p1 = p0 + picture;
            const std::array<glm::vec2, 4> uv = tileUvs(tileset, shown, cell);

            const uint32_t base = static_cast<uint32_t>(chunk.vertices.size()) - run.firstVertex;
            chunk.vertices.push_back({.position = p0, .uv = uv[0], .color = color});
            chunk.vertices.push_back({.position = {p1.x, p0.y}, .uv = uv[1], .color = color});
            chunk.vertices.push_back({.position = p1, .uv = uv[2], .color = color});
            chunk.vertices.push_back({.position = {p0.x, p1.y}, .uv = uv[3], .color = color});
            for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
                chunk.indices.push_back(base + i);
            }
            run.vertexCount += 4;
            run.indexCount += 6;
            chunk.bounds = math2d::unite(chunk.bounds, {.min = p0, .max = p1});
        }
    }
}

void CRenderer2D::animateChunk(const MapEntry_t& entry, Chunk_t& chunk) const {
    for (const AnimatedTile_t& animated : chunk.animated) {
        const Tileset_t& tileset = entry.map.tilesets[animated.tileset];
        const int32_t shown = animationFrame(tileset.tiles[animated.tileData].animation, m_time);
        const std::array<glm::vec2, 4> uv = tileUvs(tileset, shown, animated.cell);
        for (uint32_t i = 0; i < 4; ++i) {
            chunk.vertices[animated.firstVertex + i].uv = uv[i];
        }
    }
}

// Rebuilds dirty chunks, moves animated tiles to the current time and adds one item per non-empty chunk of every
// drawn layer. Chunk bounds use the first camera's y direction.
void CRenderer2D::prepareTilemaps(bool yDown) {
    for (uint32_t d = 0; d < m_mapDraws.size(); ++d) {
        const MapDraw_t& mapDraw = m_mapDraws[d];
        MapEntry_t* entry = m_maps.find(mapDraw.map.index, mapDraw.map.generation);
        if (entry == nullptr || entry->map.layers.empty()) {
            continue;
        }
        const int32_t layerCount = static_cast<int32_t>(entry->map.layers.size());
        const int32_t first = std::max(mapDraw.draw.firstLayer, 0);
        const int32_t last = mapDraw.draw.lastLayer < 0 ? layerCount - 1 : std::min(mapDraw.draw.lastLayer, layerCount - 1);
        const glm::mat3x2 toWorld = mapMatrix(mapDraw.draw, yDown);
        const glm::vec2 layerParallax = layerSettings(mapDraw.draw.layer).parallax;
        for (int32_t l = first; l <= last; ++l) {
            const MapLayer_t& layer = entry->map.layers[l];
            if (layer.type != ELayerType::kTiles || !layer.visible || layer.opacity <= 0.0f) {
                continue;
            }
            const uint32_t key = parallaxKey(layerParallax * layer.parallax);
            std::vector<Chunk_t>& chunks = entry->layers[l].chunks;
            for (uint32_t c = 0; c < chunks.size(); ++c) {
                Chunk_t& chunk = chunks[c];
                if (chunk.dirty) {
                    rebuildChunk(*entry, l, chunk);
                } else if (!chunk.animated.empty()) {
                    animateChunk(*entry, chunk);
                }
                if (chunk.indices.empty()) {
                    continue;
                }
                const glm::vec2 a = toWorld * glm::vec3{chunk.bounds.min, 1.0f};
                const glm::vec2 b = toWorld * glm::vec3{chunk.bounds.max, 1.0f};
                m_items.push_back({.kind = EItem::kChunk,
                                   .index = d,
                                   .mapLayer = l,
                                   .chunk = c,
                                   .layer = mapDraw.draw.layer,
                                   .order = mapDraw.draw.order + (l - first),
                                   .parallax = key,
                                   .sequence = m_mapDrawSequence[d],
                                   .sub = c,
                                   .bounds = {.min = glm::min(a, b), .max = glm::max(a, b)}});
            }
        }
    }
}

void CRenderer2D::appendChunk(ListBuilder_t& builder, const Item_t& item, const ViewState_t& state, const glm::mat3x2& matrix) {
    const MapDraw_t& mapDraw = m_mapDraws[item.index];
    MapEntry_t* entry = m_maps.find(mapDraw.map.index, mapDraw.map.generation);
    if (entry == nullptr) {
        return;
    }
    const Chunk_t& chunk = entry->layers[item.mapLayer].chunks[item.chunk];
    const glm::mat3x2 transform = compose(matrix, mapMatrix(mapDraw.draw, state.camera.yDown()));
    const std::span<const Draw2DVertex_t> vertices(chunk.vertices);
    const std::span<const uint32_t> indices(chunk.indices);
    for (const Run_t& run : chunk.runs) {
        builder.use(run.texture, EDraw2DMode::kColor, EDraw2DBlend::kAlpha, transform, state.scissor);
        builder.mesh(vertices.subspan(run.firstVertex, run.vertexCount), indices.subspan(run.firstIndex, run.indexCount));
    }
}

}  // namespace zigzag
