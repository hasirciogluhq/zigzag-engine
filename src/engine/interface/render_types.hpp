#pragma once

// Renderer001 types (render.dll: the 3D frame). Backend-independent; no SDL type appears here.
//
// Conventions (same in every module that draws):
//   - Right-handed coordinate system, +Y up, yaw = 0 looks toward -Z.
//   - Projection depth 0..1 (glm::perspectiveRH_ZO / orthoRH_ZO). Matrices are glm column-major.
//   - Colours handed to the renderer (clear colour, debug lines, text) are linear HDR values.
//   - Units: metres, seconds, radians.
//
// What a surface looks like is a material (IMaterials, MaterialId_t), what light arrives is lighting.dll's, what is
// skipped is visibility.dll's, how the image is finished is postfx.dll's. The renderer owns geometry (meshes), the
// views, the pass order, sorting, batching and instancing.

#include "engine/interface/graphics_types.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_visibility.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

class IGraphics;
class IShaders;
class IMaterials;
class ILighting;
class IPostFx;
class IText;
class IVars;
class IVisibilityWorld;

// ---------------------------------------------------------------------------
// Handles: index + generation. generation == 0 is invalid (default-constructed = invalid).
// A destroyed handle never resolves again: calls with it are ignored.
// ---------------------------------------------------------------------------
template <typename Tag>
struct RenderHandle_t {
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    [[nodiscard]] constexpr explicit operator bool() const { return valid(); }
    friend constexpr bool operator==(const RenderHandle_t&, const RenderHandle_t&) = default;
};

struct MeshTag_t;
using MeshHandle_t = RenderHandle_t<MeshTag_t>;

inline constexpr uint32_t kMaxViews = 16;              // setView() calls per frame
inline constexpr uint32_t kMaxDebugLines = 65536;      // per frame
inline constexpr uint32_t kMaxBones = kMaterialMaxBones;  // joints per skinned draw (vertex b2 is 8 KB)
inline constexpr uint32_t kMaxRenderLayers = 32;       // DrawItem_t::layer is 0..31

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

// Every pointer is the host's, initialized before the renderer and alive until it is shut down.
struct RendererDesc_t {
    IGraphics* graphics = nullptr;    // required
    IShaders* shaders = nullptr;      // required: the renderer's own shaders (debug lines, world-space text)
    IMaterials* materials = nullptr;  // required: every draw's look
    // What lit materials read (lighting.hlsli) and the shadow views. nullptr: no shadows and no light bindings;
    // then draw only materials that do not include lighting.hlsli (unlit and the like).
    ILighting* lighting = nullptr;
    IVisibilityWorld* visibility = nullptr;  // nullptr: nothing is culled
    IPostFx* postfx = nullptr;               // nullptr: the HDR image is blitted into the output unfinished
    IText* text = nullptr;                   // nullptr: submitText() draws nothing
    // render_scale (float 0.25..2, 1: HDR target size per view pixel), render_instancing (bool, on).
    // nullptr: the defaults.
    IVars* vars = nullptr;
};

struct RenderCaps_t {
    const char* backendName = "";
    uint32_t maxTextureSize = 0;
    uint32_t maxViews = kMaxViews;
    bool depthZeroToOne = true;
};

// The last endFrame(), summed over its views (except meshes: alive now).
struct RenderStats_t {
    uint32_t views = 0;
    uint32_t submitted = 0;        // draw items submitted
    uint32_t visible = 0;          // item x camera view pairs that reached a colour pass
    uint32_t culled = 0;           // item x camera view pairs dropped by visibility.dll
    uint32_t batches = 0;          // colour-pass draws of items (an instanced draw is one batch)
    uint32_t instances = 0;        // items drawn inside instanced batches (colour passes)
    uint32_t lodDraws = 0;         // items drawn in colour passes with a LOD above 0
    uint32_t fallbacks = 0;        // colour-pass items drawn with a fallback or error material
    uint32_t notDrawn = 0;         // colour-pass items without a pipeline (stale material, skipped, not ready)
    uint32_t drawCalls = 0;        // every GPU draw of the renderer (shadow, surface, colour, motion, text, lines)
    uint32_t triangles = 0;        // of the colour, shadow, surface and motion passes
    uint32_t shadowViews = 0;
    uint32_t shadowDrawCalls = 0;
    uint32_t debugLines = 0;
    uint32_t textGlyphs = 0;
    uint32_t passes = 0;           // render passes the renderer began (postfx's not counted)
    uint32_t meshes = 0;
    uint32_t surfaceDrawCalls = 0;  // in the surface passes, for effects with EPostNeed::kSurface
    uint32_t motionDrawCalls = 0;   // in the motion passes, for effects with EPostNeed::kMotion: 1 per view, and what moved
    std::size_t motionBytes = 0;    // main memory that holds the transforms and bones of two frames for them
};

// ---------------------------------------------------------------------------
// Mesh
// ---------------------------------------------------------------------------

// Vertex inputs as the material slot convention lists them (i_materials.hpp).
enum class EVertexLayout : uint8_t {
    kPosNormalUv,      // loc 0 float3 position, 1 float3 normal, 2 float2 uv = 32 bytes (Vertex_t)
    kPosNormalUvSkin,  // + loc 3 ubyte4 joints (raw indices), 4 float4 weights = 52 bytes (anim::SkinnedVertex_t)
};

enum class EIndexType : uint8_t {
    kUint16,
    kUint32,
};

[[nodiscard]] constexpr uint32_t vertexStride(EVertexLayout layout) {
    switch (layout) {
        case EVertexLayout::kPosNormalUv: return 32;
        case EVertexLayout::kPosNormalUvSkin: return 52;
    }
    return 0;
}

[[nodiscard]] constexpr uint32_t indexSize(EIndexType type) {
    return type == EIndexType::kUint16 ? 2u : 4u;
}

// The data is copied to the GPU in createMesh(); the spans are not kept.
struct MeshDesc_t {
    const char* debugName = "";
    EVertexLayout layout = EVertexLayout::kPosNormalUv;
    std::span<const std::byte> vertexData;
    EIndexType indexType = EIndexType::kUint32;
    std::span<const std::byte> indexData;
    // Both set: a dynamic mesh with room for this many, changed with IRenderer::updateMesh(). It may start empty.
    // Both 0: a static mesh.
    uint32_t maxVertices = 0;
    uint32_t maxIndices = 0;
};

// Builds a MeshDesc_t from typed vertex / index arrays. E.g.: makeMeshDesc<Vertex_t, uint32_t>("box", v, i)
template <typename Vertex, typename Index>
[[nodiscard]] MeshDesc_t makeMeshDesc(const char* name, std::span<const Vertex> vertices, std::span<const Index> indices,
                                      EVertexLayout layout = EVertexLayout::kPosNormalUv) {
    static_assert(std::is_trivially_copyable_v<Vertex>);
    static_assert(sizeof(Index) == 2 || sizeof(Index) == 4, "index must be 16 or 32 bit");
    return MeshDesc_t{
        .debugName = name,
        .layout = layout,
        .vertexData = std::as_bytes(vertices),
        .indexType = sizeof(Index) == 2 ? EIndexType::kUint16 : EIndexType::kUint32,
        .indexData = std::as_bytes(indices),
    };
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------
struct FrameDesc_t {
    float timeSeconds = 0.0f;
    float deltaSeconds = 0.0f;
};

// One camera of the frame. Near and far planes are read from the projection.
struct ViewDesc_t {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};  // perspectiveRH_ZO or orthoRH_ZO
    // Invalid: this frame's swapchain image. A texture: a colour target (EGpuTextureUsage::kColorTarget) of the
    // host's (render-to-texture); the renderer never destroys it.
    GpuTextureHandle_t target;
    // Pixels of the target the view covers (split screen); width or height 0: the whole target. Only this
    // rectangle is written.
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    PostStackId_t postStack;              // IPostFx stack; invalid: the image is copied unfinished
    uint32_t layerMask = ~0u;             // draws whose layer bit is set here (DrawItem_t::layer)
    glm::vec4 clearColor{0.0f, 0.0f, 0.0f, 1.0f};  // linear HDR, where nothing is drawn
    bool encodeSrgb = false;              // texture targets: write sRGB-encoded values into a non-sRGB format
    // The camera's own number, the same every frame and used by one view per frame (a second one gets no history, see
    // lastError()). With it post effects find their images and the matrices of the last frame, and an effect with
    // EPostNeed::kJitter moves the drawn picture by less than a pixel. `projection` stays the camera without that.
    // 0: no history, no jitter, no motion.
    uint32_t historyId = 0;
    // The camera jumped (respawn, teleport, another player's eyes): nothing of the last frame is used in this one.
    bool cameraCut = false;
};

// One object to draw. submit() copies it (bones and LODs included); nothing is kept from the caller after the call.
struct DrawItem_t {
    MeshHandle_t mesh;     // invalid or stale: not drawn (unless fullscreen)
    MaterialId_t material;  // IMaterials instance; stale or invalid: not drawn
    glm::mat4 transform{1.0f};
    // Skin matrices for a kPosNormalUvSkin mesh (node world * inverse bind), at most kMaxBones. Empty on a skinned
    // mesh: the bind pose (identity matrices).
    std::span<const glm::mat4> bones;
    // The meshes of LOD 1, 2, ... (LOD 0 is `mesh`), at most kVisibilityMaxLods - 1; empty: always `mesh`. Every view
    // draws the LOD visibility.dll picked for it (VisibilityObject_t::lodDistances) or the game's ILodPicker, one beyond
    // the list draws the last entry. A stale entry, or one whose vertex layout is not that of `mesh`, draws the next
    // finer valid one.
    std::span<const MeshHandle_t> lods;
    // The object's handle in the IVisibilityWorld given to initialize(). 0: never culled, LOD 0 without a picker.
    VisibilityHandle_t visibility = 0;
    uint8_t layer = 0;       // 0..31; a view draws it when (layerMask >> layer) & 1
    bool castShadow = true;  // also needs a material that casts shadows
    // A full-screen triangle without a mesh (draw(3, 1, 0)), for materials like the built-in sky. Never culled,
    // never in shadow passes.
    bool fullscreen = false;
    // For post effects that want the motion of each pixel: the same number every frame for the same drawn thing, one draw per
    // number. A thing that moves, turns or bends needs one, or it gets the motion of the ground behind it. It has no motion in
    // the first frame of its number, after a frame without it, and with another mesh: so a thing that jumps (respawn, teleport)
    // leaves the number out for one frame or takes a new one. 0: it stands still in the world.
    uint64_t motionId = 0;
};

// ---------------------------------------------------------------------------
// Another rule for the LOD of a draw than the distances of visibility.dll (IRenderer::setLodPicker)
// ---------------------------------------------------------------------------
struct LodView_t {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::vec3 eye{0.0f};
};

inline constexpr uint32_t kLodByDistance = ~0u;  // LodRequest_t::lod: the one visibility.dll picks

// A submitted draw with LOD meshes.
struct LodRequest_t {
    MeshHandle_t mesh;                     // DrawItem_t::mesh
    const glm::mat4* transform = nullptr;  // valid inside pick()
    uint32_t lodCount = 0;                 // DrawItem_t::lods: `lod` may be 0..lodCount, more is lodCount
    uint32_t lod = kLodByDistance;         // the answer
};

class ILodPicker {
public:
    virtual ~ILodPicker() = default;
    // Once per camera view inside endFrame(), with every draw of its layers that has LOD meshes, seen or not: the
    // view's shadows use the answer too.
    virtual void pick(const LodView_t& view, std::span<LodRequest_t> requests) = 0;
};

// World-space text through IText. Laid out in submitText(); drawn in every view that shows its layer (depth-tested,
// not depth-written, alpha-blended after the transparent queue).
struct WorldText_t {
    FamilyId_t family = kNoFamily;  // IText family
    std::string_view utf8;          // read inside the call
    // The text plane: +X right, +Y up, the text faces +Z. Billboard: only the translation (and the scale of the
    // first column) are used, the text faces the camera of each view.
    glm::mat4 transform{1.0f};
    float height = 0.25f;     // world units of one em
    float pixelSize = 32.0f;  // the size the glyphs are rasterized at (kBitmap fonts; kSdf fonts scale)
    float maxWidth = 0.0f;    // world units; > 0: wrapped at this width
    ETextAlignment align = ETextAlignment::kLeft;  // of the lines inside the text block
    glm::vec2 pivot{0.5f, 0.5f};  // the point of the text block at the origin: (0, 0) top-left, (1, 1) bottom-right
    glm::vec4 color{1.0f};        // linear HDR, alpha multiplies coverage
    uint8_t layer = 0;
    bool billboard = false;
};

}  // namespace zigzag
