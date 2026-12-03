#pragma once

#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_renderer2d.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"
#include "engine/render2d/api.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/mat3x2.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

inline constexpr char kVarPixelPerfect[] = "r2d_pixel_perfect";
inline constexpr char kVarDebugShapes[] = "r2d_debug_shapes";
inline constexpr char kVarCull[] = "r2d_cull";

// Slots with generations: a removed slot's generation goes up, so every old handle to it stays stale.
template <typename T>
struct Pool_t {
    struct Entry_t {
        T value{};
        uint32_t generation = 1;
        bool alive = false;
    };
    std::vector<Entry_t> entries;
    std::vector<uint32_t> freeSlots;

    // index, generation
    std::pair<uint32_t, uint32_t> add(T value) {
        uint32_t index = 0;
        if (!freeSlots.empty()) {
            index = freeSlots.back();
            freeSlots.pop_back();
        } else {
            index = static_cast<uint32_t>(entries.size());
            entries.emplace_back();
        }
        entries[index].value = std::move(value);
        entries[index].alive = true;
        return {index, entries[index].generation};
    }

    T* find(uint32_t index, uint32_t generation) {
        if (generation == 0 || index >= entries.size() || !entries[index].alive || entries[index].generation != generation) {
            return nullptr;
        }
        return &entries[index].value;
    }

    bool remove(uint32_t index, uint32_t generation) {
        if (find(index, generation) == nullptr) {
            return false;
        }
        entries[index].value = T{};
        entries[index].alive = false;
        ++entries[index].generation;
        freeSlots.push_back(index);
        return true;
    }

    void clear() {
        entries.clear();
        freeSlots.clear();
    }
};

// Vertices, indices and commands of one draw2d list. use() starts a command unless the last one has the same state,
// so neighbours with one texture and blend become one batch; nothing is ever reordered.
struct ListBuilder_t {
    std::vector<Draw2DVertex_t> vertices;
    std::vector<uint32_t> indices;
    std::vector<Draw2DCommand_t> commands;

    void clear();
    void use(Draw2DTexture_t texture, EDraw2DMode mode, EDraw2DBlend blend, const glm::mat3x2& transform,
             const Draw2DRect_t& scissor = {});
    void quad(const std::array<Draw2DVertex_t, 4>& corners);  // TL, TR, BR, BL
    void mesh(std::span<const Draw2DVertex_t> meshVertices, std::span<const uint32_t> meshIndices);
    [[nodiscard]] Draw2DList_t list() const;
};

[[nodiscard]] uint32_t packColor(const glm::vec4& color);
[[nodiscard]] glm::mat3x2 compose(const glm::mat3x2& outer, const glm::mat3x2& inner);  // outer(inner(p))
// world -> target pixels of a camera whose viewport's top-left sits at origin.
[[nodiscard]] glm::mat3x2 cameraMatrix(const CCamera2D& camera, glm::vec2 origin);
// The same matrix for something on a parallax layer: it sees the camera at eye * parallax.
[[nodiscard]] glm::mat3x2 withShift(const glm::mat3x2& matrix, glm::vec2 shift);

// IRenderer2D (Renderer2D001). See i_renderer2d.hpp and docs/2d.md.
class RENDER2D_API CRenderer2D final : public IRenderer2D {
public:
    bool initialize(const Renderer2DDesc_t& desc) override;
    void shutdown() override;
    const std::string& lastError() const override { return m_lastError; }

    Texture2DId_t createTexture(const Image_t& image, EDraw2DFilter filter) override;
    void destroyTexture(Texture2DId_t texture) override;
    Atlas2DId_t createAtlas(const Atlas_t& atlas, EDraw2DFilter filter) override;
    Atlas2DId_t createAtlasFromTexture(Texture2DId_t texture, std::span<const AtlasFrame_t> frames) override;
    void destroyAtlas(Atlas2DId_t atlas) override;
    Tilemap2DId_t createTilemap(const Tilemap_t& map, EDraw2DFilter filter) override;
    void destroyTilemap(Tilemap2DId_t map) override;
    bool setTile(Tilemap2DId_t map, int32_t layer, int32_t x, int32_t y, uint32_t gid) override;
    Font2DId_t createFont(FamilyId_t family, float sizePx) override;
    void destroyFont(Font2DId_t font) override;

    void setLayer(int32_t layer, const Layer2D_t& settings) override;
    void update(float dt) override;

    void beginFrame(const Frame2D_t& frame) override;
    void setCamera(const CCamera2D& camera, const CameraView2D_t& view) override;
    void submitSprite(const Sprite2D_t& sprite) override;
    void submitSprites(std::span<const Sprite2D_t> sprites) override;
    void submitNineSlice(const NineSlice2D_t& nineSlice) override;
    void submitTilemap(Tilemap2DId_t map, const TilemapDraw2D_t& draw) override;
    void submitText(Font2DId_t font, std::string_view utf8, const Text2D_t& text) override;
    void submitLight(const Light2D_t& light) override;
    void submitLine(glm::vec2 from, glm::vec2 to, const glm::vec4& color) override;
    void submitRect(const math2d::Rect_t& rect, const glm::vec4& color, bool filled) override;
    void submitCircle(glm::vec2 center, float radius, const glm::vec4& color, bool filled) override;
    void endFrame() override;

    Renderer2DStats_t stats() const override { return m_stats; }

private:
    // --- resources ---
    struct Texture_t {
        Draw2DTexture_t id = kNoDraw2DTexture;
        glm::vec2 size{0.0f};
    };
    struct AtlasEntry_t {
        Texture2DId_t texture;
        bool ownsTexture = false;
        std::vector<AtlasFrame_t> frames;
    };
    struct AnimatedTile_t {
        uint32_t firstVertex = 0;
        int32_t tileset = 0;
        int32_t tileData = 0;  // index into Tileset_t::tiles
        TileCell_t cell;
    };
    // Tiles of one tileset in a row of the chunk's draw order. Its indices count from firstVertex.
    struct Run_t {
        Draw2DTexture_t texture = kNoDraw2DTexture;
        uint32_t firstVertex = 0;
        uint32_t vertexCount = 0;
        uint32_t firstIndex = 0;
        uint32_t indexCount = 0;
    };
    struct Chunk_t {
        glm::ivec2 firstTile{0};
        std::vector<Draw2DVertex_t> vertices;  // map pixels (Tiled: y down)
        std::vector<uint32_t> indices;         // into vertices
        std::vector<Run_t> runs;
        std::vector<AnimatedTile_t> animated;
        math2d::Rect_t bounds;  // map pixels
        bool dirty = true;
    };
    struct LayerChunks_t {
        glm::ivec2 count{0};  // chunks across and down; 0 for a layer that is not a tile layer
        std::vector<Chunk_t> chunks;
    };
    struct MapEntry_t {
        Tilemap_t map;
        std::vector<Draw2DTexture_t> tilesetTextures;  // per tileset; none for image collections
        std::vector<LayerChunks_t> layers;             // per map layer
    };
    struct FontEntry_t {
        FamilyId_t family = kNoFamily;
        float size = 16.0f;
    };

    // --- one frame ---
    enum class EItem : uint8_t { kSprite, kNineSlice, kText, kChunk };
    struct Item_t {
        EItem kind = EItem::kSprite;
        uint32_t index = 0;      // into m_sprites / m_nineSlices / m_texts / m_mapDraws
        int32_t mapLayer = 0;    // kChunk
        uint32_t chunk = 0;      // kChunk
        int32_t layer = 0;
        int32_t order = 0;
        float y = 0.0f;
        uint32_t parallax = 0;   // index into m_parallaxKeys
        uint32_t sequence = 0;   // submission order
        uint32_t sub = 0;        // order inside one submission (map layers and chunks)
        math2d::Rect_t bounds;   // world, before the parallax shift
    };
    struct TextItem_t {
        std::vector<GlyphQuad_t> quads;
        Text2D_t style;
        float unitsPerPixel = 1.0f;  // world units per layout pixel
    };
    struct MapDraw_t {
        Tilemap2DId_t map;
        TilemapDraw2D_t draw;
    };
    enum class EShape : uint8_t { kLine, kRect, kCircle };
    struct Shape_t {
        EShape kind = EShape::kLine;
        glm::vec2 a{0.0f};
        glm::vec2 b{0.0f};  // line end, rect max, circle (radius, 0)
        glm::vec4 color{1.0f};
        bool filled = false;
    };
    struct Camera_t {
        CCamera2D camera;
        CameraView2D_t view;
    };
    // What a camera needs while its lists are built.
    struct ViewState_t {
        CCamera2D camera;
        Draw2DRect_t rect;     // in the output
        glm::mat3x2 matrix;    // world -> pixels of the target the world is drawn into
        Draw2DRect_t scissor;  // in that target; width 0: none
        bool snap = false;
        float ySign = -1.0f;   // world y per picture pixel going down: -1 in a +y-up world
    };
    struct Targets_t {
        uint32_t width = 0;
        uint32_t height = 0;
        GpuTextureHandle_t world;
        GpuTextureHandle_t light;
        GpuTextureHandle_t post;
        Draw2DTexture_t worldId = kNoDraw2DTexture;
        Draw2DTexture_t lightId = kNoDraw2DTexture;
        Draw2DTexture_t postId = kNoDraw2DTexture;
    };
    struct PageTexture_t {
        Draw2DTexture_t id = kNoDraw2DTexture;
        uint32_t version = 0;
        EGlyphRaster raster = EGlyphRaster::kBitmap;
    };

    // module.cpp
    [[nodiscard]] bool variable(const char* name, bool fallback) const;
    // The camera as it draws: its viewport set to the view's rect (in the output), pixel snap applied.
    [[nodiscard]] CCamera2D viewCamera(uint32_t index, Draw2DRect_t& rect) const;
    void destroyTargets(Targets_t& targets);
    Targets_t* ensureTargets(uint32_t slot, uint32_t width, uint32_t height, bool light, bool post);
    GpuTextureHandle_t makeTarget(uint32_t width, uint32_t height, const char* name, Draw2DTexture_t& wrapped);
    void createFalloffTexture();
    void drawCamera(uint32_t index);
    void drawLights(const ViewState_t& state, const Targets_t& targets, const CameraView2D_t& view);
    void fullQuad(ListBuilder_t& builder, Draw2DTexture_t texture, EDraw2DBlend blend, const Draw2DRect_t& rect, uint32_t color);
    void flush(ListBuilder_t& builder, uint64_t target, uint32_t width, uint32_t height);
    void clearFrame();

    // sprites.cpp
    [[nodiscard]] uint32_t parallaxKey(glm::vec2 parallax);
    [[nodiscard]] const Layer2D_t& layerSettings(int32_t layer) const;
    void addItem(Item_t item);
    void cull();
    [[nodiscard]] std::vector<uint32_t> sortedItems(uint32_t camera, const ViewState_t& state) const;
    void buildWorld(ListBuilder_t& builder, const std::vector<uint32_t>& items, const ViewState_t& state);
    void appendSprite(ListBuilder_t& builder, const Sprite2D_t& sprite, const ViewState_t& state, const glm::mat3x2& matrix,
                      glm::vec2 shift);
    void appendNineSlice(ListBuilder_t& builder, const NineSlice2D_t& nineSlice, const ViewState_t& state,
                         const glm::mat3x2& matrix, glm::vec2 shift);
    struct Source_t {
        Draw2DTexture_t texture = kNoDraw2DTexture;
        glm::vec2 textureSize{1.0f};
        PixelRect_t rect{0, 0, 1, 1};
        bool rotated = false;
        glm::vec2 sourceSize{1.0f};
        glm::vec2 offset{0.0f};
        glm::vec2 pivot{0.5f};  // normalized; the frame's
    };
    [[nodiscard]] bool spriteSource(const Sprite2D_t& sprite, Source_t& source);

    // tilemap.cpp
    void rebuildChunk(MapEntry_t& entry, int32_t layer, Chunk_t& chunk);
    void animateChunk(const MapEntry_t& entry, Chunk_t& chunk) const;
    void prepareTilemaps(bool yDown);
    void appendChunk(ListBuilder_t& builder, const Item_t& item, const ViewState_t& state, const glm::mat3x2& matrix);
    [[nodiscard]] glm::mat3x2 mapMatrix(const TilemapDraw2D_t& draw, bool yDown) const;

    // text_shapes.cpp
    void uploadTextPages();
    void appendText(ListBuilder_t& builder, const TextItem_t& text, const ViewState_t& state, const glm::mat3x2& matrix);
    void appendShapes(ListBuilder_t& builder, const ViewState_t& state, const glm::mat3x2& matrix);

    // --- state ---
    std::string m_lastError;
    IGraphics* m_graphics = nullptr;
    IDraw2D* m_draw2d = nullptr;
    IText* m_text = nullptr;
    IVisibilityFactory* m_visibilityFactory = nullptr;
    IVisibilityWorld* m_visibility = nullptr;
    IPostFx* m_postFx = nullptr;
    IVars* m_vars = nullptr;
    float m_pixelsPerUnit = 1.0f;
    int32_t m_chunkSize = 16;

    Pool_t<Texture_t> m_textures;
    Pool_t<AtlasEntry_t> m_atlases;
    Pool_t<MapEntry_t> m_maps;
    Pool_t<FontEntry_t> m_fonts;
    std::map<int32_t, Layer2D_t> m_layers;
    std::vector<PageTexture_t> m_pages;
    uint32_t m_atlasGeneration = 0;
    Draw2DTexture_t m_falloff = kNoDraw2DTexture;
    std::vector<Targets_t> m_targets;  // per camera slot
    double m_time = 0.0;

    bool m_inFrame = false;
    Frame2D_t m_frame;
    std::vector<Camera_t> m_cameras;
    std::vector<Sprite2D_t> m_sprites;
    std::vector<NineSlice2D_t> m_nineSlices;
    std::vector<TextItem_t> m_texts;
    std::vector<MapDraw_t> m_mapDraws;
    std::vector<uint32_t> m_mapDrawSequence;
    std::vector<Light2D_t> m_lights;
    std::vector<Shape_t> m_shapes;
    std::vector<Item_t> m_items;
    std::vector<glm::vec2> m_parallaxKeys;
    std::vector<std::vector<uint8_t>> m_visible;  // per camera, per item
    std::vector<VisibilityHandle_t> m_handles;    // one per item slot, moved every frame
    uint32_t m_sequence = 0;
    ListBuilder_t m_builder;
    Renderer2DStats_t m_stats;
};

}  // namespace zigzag
