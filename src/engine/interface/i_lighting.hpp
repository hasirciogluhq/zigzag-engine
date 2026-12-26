#pragma once

#include "engine/interface/graphics_types.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/shader_types.hpp"
#include "engine/interface/sun_shadow.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

class IShaders;
class IVars;

// lighting.dll interface (Lighting001): lights and shadows. The light set (handles + per-frame lights), light culling
// into clusters, the shadow views the renderer must draw and the shadow atlas they go into, the environment (ambient,
// sky, fog, reflection probe data) and the GPU data lit shaders read. Lighting never draws a mesh: the renderer draws
// the shadow views it is handed, then binds what bindings() lists and draws the scene with shaders that include
// assets/shaders/lighting.hlsli. Technique: forward clustered (a froxel grid); without storage buffers on the device a
// fixed light array in the uniform block and no clusters, behind the same interface.
//
// Order of use, main thread only (batches, never one call per object):
//   initialize -> create / set / destroy lights any time
//   every frame: beginFrame (drops last frame's submit() lights) -> submit(lights[])
//     per view:  prepare(view, frame) -> the renderer draws frame.shadowViews into frame.shadowAtlas
//                -> upload() (outside a render pass) -> in the scene pass bindLighting(graphics, bindings())
//   shutdown
//
// Conventions (same as render_types.hpp): right-handed, +Y up, depth 0..1 (perspectiveRH_ZO / orthoRH_ZO), metres,
// radians, linear colours. A light's direction is the direction the light travels.
//
// Shader binding convention (lit material shaders; registers as in shader_types.hpp, slots as in
// i_materials.hpp: fragment b0 view block and b1 material parameters are not lighting's, t0..t7 are material textures):
//   fragment uniform block b2 space3            the light block (kLightingUniformSlot)
//   fragment texture + COMPARISON sampler t8/s8 the shadow atlas (kLightingShadowAtlasSlot): a depth texture read
//                                                with SampleCmpLevelZero (less-equal); t9..t15 stay lighting's
//   fragment texture + sampler t9/s9            the screen occlusion (kLightingScreenOcclusionSlot), only with
//                                                light_screen_occlusion
//   fragment storage buffers                    lights, cluster ranges, light index list (bindStorageBuffer slots
//                                                0, 1, 2), only when clustered(). SDL_GPU places them right after
//                                                the shader's textures: HLSL registers t9, t10, t11 (t10, t11, t12
//                                                with light_screen_occlusion).
// Fog is not bound by lighting: it lives in the renderer's view block; LightingFrame_t::fog hands the values over.

inline constexpr uint32_t kLightingUniformSlot = 2;       // fragment uniform slot of the light block
inline constexpr uint32_t kLightingShadowAtlasSlot = 8;   // fragment texture slot of the shadow atlas
inline constexpr uint32_t kLightingScreenOcclusionSlot = 9;  // fragment texture slot of the screen occlusion
inline constexpr uint32_t kLightingLightsSlot = 0;       // fragment storage buffer slots (bindStorageBuffer)
inline constexpr uint32_t kLightingClustersSlot = 1;
inline constexpr uint32_t kLightingIndicesSlot = 2;

inline constexpr uint32_t kLightingMaxDirectional = 4;     // directional lights per view (highest priority kept)
inline constexpr uint32_t kLightingMaxShadows = 48;        // shadow views per view (cascades + spots + point faces)
inline constexpr uint32_t kLightingMaxCascades = 4;
inline constexpr uint32_t kLightingUniformLights = 128;    // lights per view without storage buffers
inline constexpr uint32_t kLightingMaxReflectionProbes = 8;

// Index + generation; generation 0 is invalid. A destroyed light's handle never resolves again (calls ignore it).
struct LightHandle_t {
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    [[nodiscard]] constexpr explicit operator bool() const { return valid(); }
    friend constexpr bool operator==(const LightHandle_t&, const LightHandle_t&) = default;
};

enum class ELightKind : uint8_t {
    kDirectional,  // everywhere, no range (the sun). The first shadow-casting one gets the cascades.
    kPoint,
    kSpot,
};

struct LightSource_t {
    ELightKind kind = ELightKind::kPoint;
    glm::vec3 position{0.0f};                // kPoint, kSpot
    glm::vec3 direction{0.0f, -1.0f, 0.0f};  // kDirectional, kSpot: the direction the light travels (normalized here)
    glm::vec3 color{1.0f};                   // linear
    float intensity = 1.0f;
    float range = 10.0f;                     // kPoint, kSpot: radius of influence (metres)
    float innerCone = 0.35f;                 // kSpot: half angles (radians); full light inside inner, none past outer
    float outerCone = 0.60f;
    bool castsShadows = false;
    // When light_max lights (or the shadow atlas) are full, the lowest priority loses first; ties: farther from the
    // camera loses, then the later one (handles before per-frame lights, each in creation / submit order).
    int32_t priority = 0;
};

// --- environment ---

enum class EAmbientMode : uint8_t {
    kColor,       // one colour from every direction (Ambient_t::color)
    kHemisphere,  // sky colour from above, ground colour from below, blended by the normal's Y
};

struct Ambient_t {
    EAmbientMode mode = EAmbientMode::kHemisphere;
    glm::vec3 color{0.3f};
    glm::vec3 sky{0.12f, 0.30f, 0.75f};
    glm::vec3 ground{0.10f, 0.09f, 0.08f};
    float intensity = 1.0f;
};

// What lightingSky() in lighting.hlsli draws: a gradient plus the glow and disc of the first directional light.
struct Sky_t {
    glm::vec3 zenith{0.12f, 0.30f, 0.75f};
    glm::vec3 horizon{0.60f, 0.72f, 0.88f};
    glm::vec3 ground{0.30f, 0.27f, 0.24f};
    float sunDisc = 1.0f;  // 0: no sun glow or disc
};

// colour = mix(fog.color, colour, exp(-max(distance - start, 0) * density)). density 0: no fog.
struct Fog_t {
    glm::vec3 color{0.60f, 0.72f, 0.88f};
    float density = 0.010f;
    float start = 0.0f;
};

// Data only: lighting keeps the probes and hands them out (environment()); nothing renders or filters a probe yet,
// and lighting.hlsli does not read them.
struct ReflectionProbe_t {
    glm::vec3 position{0.0f};
    glm::vec3 boxMin{-10.0f};  // influence box (world space)
    glm::vec3 boxMax{10.0f};
    float intensity = 1.0f;
    GpuTextureHandle_t cubemap;  // the caller's (6-layer) texture; may be invalid
};

struct Environment_t {
    Ambient_t ambient;
    Sky_t sky;
    Fog_t fog;
    uint32_t probeCount = 0;  // used entries of probes
    std::array<ReflectionProbe_t, kLightingMaxReflectionProbes> probes{};
};

// --- per view ---

struct LightingView_t {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};  // perspectiveRH_ZO (clusters are built for a perspective projection)
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    uint32_t width = 0;  // viewport in pixels (sets the cluster tile rows); 0: 16 x 9 tiles
    uint32_t height = 0;
    glm::vec2 jitter{0.0f};  // how far the picture is moved against `projection`: pixels, +x right, +y down
};

// The froxel grid: tilesX x tilesY screen tiles (NDC, row 0 at the top) x `slices` depth slices, spaced
// exponentially from nearPlane to farPlane (view depth). Cluster index = x + tilesX * (y + tilesY * slice).
struct ClusterGrid_t {
    uint32_t tilesX = 16;
    uint32_t tilesY = 9;
    uint32_t slices = 24;
    float nearPlane = 0.1f;
    float farPlane = 100.0f;

    [[nodiscard]] constexpr uint32_t count() const { return tilesX * tilesY * slices; }
};

// A light's entry in the cluster light index list: first index, count.
struct ClusterRange_t {
    uint32_t offset = 0;
    uint32_t count = 0;
};

// Pixels in the shadow atlas: the viewport and scissor the renderer draws a shadow view with.
struct ShadowRect_t {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;  // 0: not placed
    uint32_t height = 0;

    friend constexpr bool operator==(const ShadowRect_t&, const ShadowRect_t&) = default;
};

enum class EShadowViewKind : uint8_t { kCascade, kSpot, kPointFace };

// One depth-only view the renderer draws into the atlas (begin a pass on LightingFrame_t::shadowAtlas, clear it once,
// then per view: setViewport + setScissor to rect, draw the shadow casters with viewProjection).
struct ShadowView_t {
    uint32_t light = 0;        // index into LightingFrame_t::lights
    EShadowViewKind kind = EShadowViewKind::kCascade;
    uint32_t index = 0;        // cascade number, or the cube face (+X, -X, +Y, -Y, +Z, -Z)
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::mat4 viewProjection{1.0f};
    glm::vec3 eye{0.0f};       // for culling: VisibilityView_t::eye
    float farDistance = 0.0f;  // for culling: VisibilityView_t::farDistance (0: the frustum alone)
    bool orthographic = false;
    ShadowRect_t rect;
    // For the shadow pipeline (GpuPipelineDesc_t::depthBias*); every view of a frame has the same values.
    float depthBiasConstant = 0.0f;
    float depthBiasSlope = 0.0f;
};

// A light that made it into this view, in GPU order.
struct VisibleLight_t {
    LightHandle_t handle;       // invalid for a per-frame light
    uint32_t submitted = ~0u;   // per-frame lights: index in this frame's submit order
    ELightKind kind = ELightKind::kPoint;
    uint32_t gpuIndex = 0;      // directional: index in the block's directional array; others: in the light list
    int32_t firstShadow = -1;   // index into shadowViews, -1: no shadow
    uint32_t shadowCount = 0;   // cascades, 1 (spot) or 6 (point)
};

struct LightingFrame_t {
    std::vector<VisibleLight_t> lights;       // directional first, then the clustered ones in light-list order
    std::vector<ShadowView_t> shadowViews;    // draw each before upload()
    GpuTextureHandle_t shadowAtlas;           // depth target (invalid without a graphics device)
    EGpuFormat shadowAtlasFormat = EGpuFormat::kUndefined;
    uint32_t shadowAtlasSize = 0;
    std::array<float, kLightingMaxCascades + 1> cascadeSplits{};  // view depths: cascade c covers [c, c + 1]
    uint32_t cascadeCount = 0;
    ClusterGrid_t grid;
    Fog_t fog;                    // the environment's fog, for the renderer's view block (lighting binds no fog)
    uint32_t droppedLights = 0;  // over light_max (or the directional limit), lowest priority first
    uint32_t droppedShadows = 0;  // shadow casters that got no atlas space (or shadow_quality too low)
    SunShadow_t sun;              // for readers of the atlas outside lighting.hlsli (post effects)
};
static_assert(kSunMaxCascades == kLightingMaxCascades);

// --- GPU bindings ---

enum class ELightingBinding : uint8_t { kUniform, kTexture, kStorageBuffer };

struct LightingBinding_t {
    ELightingBinding kind = ELightingBinding::kUniform;
    EShaderStage stage = EShaderStage::kFragment;
    uint32_t slot = 0;
    std::span<const std::byte> bytes;  // kUniform: setUniformBytes data, valid until the next prepare()
    GpuTextureHandle_t texture;        // kTexture
    GpuSamplerHandle_t sampler;        // kTexture (a comparison sampler for the shadow atlas)
    GpuBufferHandle_t buffer;          // kStorageBuffer
    const char* name = "";
};

// Binds every entry inside a render pass (after bindPipeline).
inline void bindLighting(IGraphics& graphics, std::span<const LightingBinding_t> bindings) {
    for (const LightingBinding_t& binding : bindings) {
        switch (binding.kind) {
            case ELightingBinding::kUniform: graphics.setUniformBytes(binding.stage, binding.slot, binding.bytes); break;
            case ELightingBinding::kTexture: graphics.bindTexture(binding.stage, binding.slot, binding.texture, binding.sampler); break;
            case ELightingBinding::kStorageBuffer: graphics.bindStorageBuffer(binding.stage, binding.slot, binding.buffer); break;
        }
    }
}

struct LightingDesc_t {
    IGraphics* graphics = nullptr;  // nullptr: CPU only (prepare works, upload and bindings do nothing)
    IShaders* shaders = nullptr;    // kept for later (probe filtering); may be nullptr
    // light_max (int, 256), shadow_quality (int 0..3, 2), shadow_distance (float, 60), shadow_cascades (int 1..4, 4),
    // shadow_atlas_size (int, 4096), shadow_bias (float, 1), light_screen_occlusion (bool, false; read in initialize).
    // nullptr: the defaults.
    IVars* vars = nullptr;
};

struct LightingStats_t {
    uint32_t lights = 0;          // handles alive
    uint32_t submitted = 0;       // per-frame lights this frame
    // Of the last prepare():
    uint32_t directional = 0;
    uint32_t clustered = 0;       // point + spot lights in the light list
    uint32_t dropped = 0;
    uint32_t shadowViews = 0;
    uint32_t droppedShadows = 0;
    uint32_t clusterEntries = 0;  // light index list length
    uint32_t clusterOverflow = 0; // entries that did not fit the index list (lights missing in some clusters)
    bool clusteredMode = true;    // false: the uniform light array fallback
};

class ILighting {
public:
    virtual ~ILighting() = default;

    // Calling it again starts over (every light is forgotten). false: GPU resources could not be made (lastError()).
    [[nodiscard]] virtual bool initialize(const LightingDesc_t& desc) = 0;
    virtual void shutdown() = 0;  // frees the GPU resources; lights are forgotten
    [[nodiscard]] virtual const char* lastError() const = 0;

    // --- lights as handles ---
    [[nodiscard]] virtual LightHandle_t create(const LightSource_t& light) = 0;
    virtual bool set(LightHandle_t handle, const LightSource_t& light) = 0;  // false: stale handle
    virtual void destroy(LightHandle_t handle) = 0;                         // stale: nothing
    [[nodiscard]] virtual std::optional<LightSource_t> get(LightHandle_t handle) const = 0;

    // --- per-frame lights ---
    virtual void beginFrame() = 0;  // drops the lights submitted since the last beginFrame
    virtual void submit(std::span<const LightSource_t> lights) = 0;

    // --- environment ---
    virtual void setEnvironment(const Environment_t& environment) = 0;
    [[nodiscard]] virtual const Environment_t& environment() const = 0;

    // --- per view ---
    // Picks the lights (light_max), culls them into clusters (jobs on threads.dll), picks the shadow casters and
    // places their views in the atlas, and builds the light block. Overwrites everything in `frame`.
    virtual void prepare(const LightingView_t& view, LightingFrame_t& frame) = 0;
    // Sends the light list and the clusters of the last prepare() to the GPU. Outside a render pass.
    virtual void upload() = 0;
    // What lit shaders read, for bindLighting() (empty without a device). Valid until the next initialize / shutdown;
    // the uniform bytes change with every prepare().
    [[nodiscard]] virtual std::span<const LightingBinding_t> bindings() const = 0;
    // Defines a lit shader must be compiled with: ZIGZAG_LIGHTING_UNIFORM_LIGHTS when not clustered,
    // ZIGZAG_LIGHTING_SCREEN_OCCLUSION with light_screen_occlusion. They do not change until the next initialize().
    [[nodiscard]] virtual std::vector<ShaderDefine_t> shaderDefines() const = 0;
    [[nodiscard]] virtual bool clustered() const = 0;

    // CPU copy of the last prepare()'s clusters: ranges per cluster into indices; indices are light-list positions
    // (VisibleLight_t::gpuIndex). Valid until the next prepare().
    [[nodiscard]] virtual std::span<const ClusterRange_t> clusterRanges() const = 0;
    [[nodiscard]] virtual std::span<const uint32_t> clusterIndices() const = 0;

    [[nodiscard]] virtual LightingStats_t stats() const = 0;

    // How much light reaches each pixel of the view that is drawn next, a texture that covers it: r ambient, g the first
    // directional light (1: all of it). Changes bindings(); stays until the next call. Invalid: all light everywhere.
    // false: light_screen_occlusion was off in initialize(), the lit shaders have no such texture and nothing changes.
    virtual bool setScreenOcclusion(GpuTextureHandle_t image) = 0;
};

inline constexpr char kLightingInterface[] = "Lighting001";

}  // namespace zigzag
