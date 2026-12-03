#pragma once

#include "engine/core/camera2d.hpp"
#include "engine/core/data2d.hpp"
#include "engine/core/math2d.hpp"
#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_text.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

class IGraphics;
class IDraw2D;
class IText;
class IVisibilityFactory;
class IPostFx;
class IVars;

// render2d.dll: the 2D scene renderer. Sprites, atlases, tilemaps, layers and sorting, 2D cameras, 2D text, 2D lights
// and debug shapes. It draws only through draw2d (one fixed shader: tint, alpha, additive, flip, nine-slice, nearest /
// linear sampling), culls through visibility and finishes the image through postfx. Main thread only.
//
// Units: world units. A sprite's picture covers (pixels / pixelsPerUnit) world units at scale 1; a tile of a map the
// same. Which way +y points comes from the camera (CCamera2D::setYDown; +y up by default).
//
// A frame:  beginFrame(output) -> setCamera(...) once per view -> submit* (any order, between beginFrame and
// endFrame; everything submitted is seen by every camera) -> endFrame() (sorts, culls, builds the lists and draws
// each camera into its viewport of the output).
// Draw order inside a camera: layer (low first), then order (low first), then, in layers with ySort, by y (what is
// lower on screen is drawn later), then submission order. Batching never reorders: neighbours with the same texture
// and blend become one draw.
//
// Handles are index + generation; a destroyed handle is stale forever and ignored wherever it is passed.

struct Texture2DId_t {
    uint32_t index = 0;
    uint32_t generation = 0;  // 0: invalid
    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    friend constexpr bool operator==(const Texture2DId_t&, const Texture2DId_t&) = default;
};

struct Atlas2DId_t {
    uint32_t index = 0;
    uint32_t generation = 0;
    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    friend constexpr bool operator==(const Atlas2DId_t&, const Atlas2DId_t&) = default;
};

struct Tilemap2DId_t {
    uint32_t index = 0;
    uint32_t generation = 0;
    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    friend constexpr bool operator==(const Tilemap2DId_t&, const Tilemap2DId_t&) = default;
};

struct Font2DId_t {
    uint32_t index = 0;
    uint32_t generation = 0;
    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    friend constexpr bool operator==(const Font2DId_t&, const Font2DId_t&) = default;
};

struct Renderer2DDesc_t {
    IGraphics* graphics = nullptr;            // required: off-screen targets for lights and post effects
    IDraw2D* draw2d = nullptr;                // required: every draw goes through it
    IText* text = nullptr;                    // nullptr: no text (submitText does nothing)
    IVisibilityFactory* visibility = nullptr; // nullptr: no culling (everything is drawn)
    IPostFx* postFx = nullptr;                // nullptr: post stacks are ignored
    IVars* vars = nullptr;                    // r2d_pixel_perfect, r2d_debug_shapes, r2d_cull; nullptr: defaults
    float pixelsPerUnit = 1.0f;               // image pixels per world unit for sprites and tiles
    uint32_t chunkSize = 16;                  // tilemap chunks are chunkSize x chunkSize tiles
};

struct Frame2D_t {
    uint64_t output = 0;  // packGraphicsTexture(colour target), or 0: this frame's swapchain image
    uint32_t width = 0;   // output size in pixels
    uint32_t height = 0;
    double time = -1.0;   // seconds; >= 0 sets the clock (animated tiles), < 0 keeps the clock update(dt) advances
};

// How a camera draws. Lights or a post stack make the camera draw into off-screen targets first; such a camera
// always clears its viewport.
struct CameraView2D_t {
    Draw2DRect_t viewport;           // pixels of the output; width <= 0: the whole output. The camera's own viewport
                                     // size is set to this rect's size.
    uint32_t layerMask = ~0u;        // a sprite of layer L is drawn when bit (L & 31) is set
    PostStackId_t postStack;         // invalid: no post effects
    bool clear = true;               // fill the viewport with clearColor first
    glm::vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};
    bool pixelPerfect = false;       // like r2d_pixel_perfect, for this camera only
    bool lighting = false;           // multiply the world by ambient + the submitted lights
    glm::vec3 ambient{1.0f};         // light everywhere, 0..1
};

// One sprite. Source: an atlas frame when atlas is valid, else the whole texture when texture is valid, else a plain
// coloured square of 1 x 1 world units (particles, blocks).
struct Sprite2D_t {
    Atlas2DId_t atlas;
    uint32_t frame = 0;  // index into the atlas's frames
    Texture2DId_t texture;
    glm::vec2 position{0.0f};  // world; the pivot lands here
    float rotation = 0.0f;     // radians, counter-clockwise in a +y-up world, around the pivot
    glm::vec2 scale{1.0f};
    glm::vec2 pivot{0.5f};     // normalized in the untrimmed picture, (0, 0) = top-left
    bool framePivot = false;   // use the atlas frame's pivot instead of `pivot`
    glm::vec4 color{1.0f};     // tint and alpha, multiplied with the texture
    bool flipX = false;        // mirrored around the pivot
    bool flipY = false;
    int32_t layer = 0;
    int32_t order = 0;
    EDraw2DBlend blend = EDraw2DBlend::kAlpha;  // kAlpha or kAdditive
};

// A sprite stretched to `size` world units whose border pixels keep their size (corners never stretch).
// sprite.scale is ignored; rotated atlas frames are not supported (drawn as plain sprites).
struct NineSlice2D_t {
    Sprite2D_t sprite;
    glm::vec2 size{1.0f};
    NineSlice_t borders;  // pixels of the picture
};

struct Layer2D_t {
    bool ySort = false;
    glm::vec2 parallax{1.0f};  // 1 = moves with the camera, 0 = fixed on screen, 0.5 = half as fast (far away)
    bool visible = true;
};

// A tilemap drawn as a range of its tile layers. Map pixels become world units through pixelsPerUnit; the map's
// top-left (Tiled's origin) lands on position, its rows go down the screen whatever the camera's y direction.
struct TilemapDraw2D_t {
    glm::vec2 position{0.0f};
    int32_t firstLayer = 0;  // indices into Tilemap_t::layers (non-tile layers are skipped)
    int32_t lastLayer = -1;  // -1: the last
    int32_t layer = 0;       // sort layer; map layer i is drawn with order + i
    int32_t order = 0;
};

struct Text2D_t {
    glm::vec2 position{0.0f};  // top-left of the text box
    float size = 0.0f;         // em size in world units; 0: the font's pixel size / pixelsPerUnit
    glm::vec4 color{1.0f};
    ETextAlignment align = ETextAlignment::kLeft;
    float maxWidth = 0.0f;     // world units; 0 = no wrapping
    int32_t layer = 0;
    int32_t order = 0;
};

// A point light: brightest at position, gone at radius. falloff is the exponent of (1 - d / radius), 0.5 .. 4.
struct Light2D_t {
    glm::vec2 position{0.0f};
    float radius = 1.0f;
    glm::vec3 color{1.0f};
    float intensity = 1.0f;  // colour * intensity is clamped to 1 per channel
    float falloff = 1.0f;
};

struct Renderer2DStats_t {
    uint32_t spritesSubmitted = 0;  // sprites + nine-slices + texts submitted this frame
    uint32_t spritesDrawn = 0;      // of those, drawn after culling (summed over cameras)
    uint32_t batches = 0;           // world draw commands after batching (summed over cameras)
    uint32_t visibleChunks = 0;     // tilemap chunks drawn (summed over cameras)
    uint32_t lights = 0;            // lights drawn (summed over cameras)
    uint32_t cameras = 0;
};

class IRenderer2D {
public:
    virtual ~IRenderer2D() = default;

    // Calling it again starts over. Defines the variables. false: a required interface is missing (lastError()).
    [[nodiscard]] virtual bool initialize(const Renderer2DDesc_t& desc) = 0;
    virtual void shutdown() = 0;  // frees every texture and target
    [[nodiscard]] virtual const std::string& lastError() const = 0;

    // --- resources ---
    [[nodiscard]] virtual Texture2DId_t createTexture(const Image_t& image, EDraw2DFilter filter = EDraw2DFilter::kNearest) = 0;
    virtual void destroyTexture(Texture2DId_t texture) = 0;
    // The atlas's sheet becomes its own texture (destroyed with the atlas).
    [[nodiscard]] virtual Atlas2DId_t createAtlas(const Atlas_t& atlas, EDraw2DFilter filter = EDraw2DFilter::kNearest) = 0;
    // Frames of a texture made by createTexture (it must outlive the atlas).
    [[nodiscard]] virtual Atlas2DId_t createAtlasFromTexture(Texture2DId_t texture, std::span<const AtlasFrame_t> frames) = 0;
    virtual void destroyAtlas(Atlas2DId_t atlas) = 0;
    // The map is copied; its tileset images become textures. Image collection tilesets are not drawn.
    [[nodiscard]] virtual Tilemap2DId_t createTilemap(const Tilemap_t& map, EDraw2DFilter filter = EDraw2DFilter::kNearest) = 0;
    virtual void destroyTilemap(Tilemap2DId_t map) = 0;
    // gid: a Tiled global id, flip bits allowed (0: empty). Only the chunk holding the tile is rebuilt.
    virtual bool setTile(Tilemap2DId_t map, int32_t layer, int32_t x, int32_t y, uint32_t gid) = 0;
    // A family from IText laid out at sizePx pixels per em.
    [[nodiscard]] virtual Font2DId_t createFont(FamilyId_t family, float sizePx) = 0;
    virtual void destroyFont(Font2DId_t font) = 0;

    // --- settings ---
    virtual void setLayer(int32_t layer, const Layer2D_t& settings) = 0;
    virtual void update(float dt) = 0;  // advances the clock of animated tiles

    // --- frame ---
    virtual void beginFrame(const Frame2D_t& frame) = 0;
    virtual void setCamera(const CCamera2D& camera, const CameraView2D_t& view) = 0;
    virtual void submitSprite(const Sprite2D_t& sprite) = 0;
    virtual void submitSprites(std::span<const Sprite2D_t> sprites) = 0;
    virtual void submitNineSlice(const NineSlice2D_t& nineSlice) = 0;
    virtual void submitTilemap(Tilemap2DId_t map, const TilemapDraw2D_t& draw) = 0;
    virtual void submitText(Font2DId_t font, std::string_view utf8, const Text2D_t& text) = 0;
    virtual void submitLight(const Light2D_t& light) = 0;
    // Debug shapes: one pixel wide, drawn over everything (after lights and post effects), when r2d_debug_shapes is on.
    virtual void submitLine(glm::vec2 from, glm::vec2 to, const glm::vec4& color) = 0;
    virtual void submitRect(const math2d::Rect_t& rect, const glm::vec4& color, bool filled = false) = 0;
    virtual void submitCircle(glm::vec2 center, float radius, const glm::vec4& color, bool filled = false) = 0;
    virtual void endFrame() = 0;

    [[nodiscard]] virtual Renderer2DStats_t stats() const = 0;  // of the last endFrame
};

inline constexpr char kRenderer2DInterface[] = "Renderer2D001";

}  // namespace zigzag
