#pragma once

#include "engine/interface/graphics_types.hpp"
#include "engine/interface/shader_types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

class IGraphics;
class IShaders;
class IVars;

// ===========================================================================================================
// Materials001 (materials.dll): what a surface looks like. Used by the 3D renderer and the 2D renderer.
//
//   template  a shader (one per pass) + typed parameters with defaults + textures with defaults + render state.
//             Built-in ones are made at initialize(); more come from createTemplate() or material files (JSON).
//   instance  create(template): its own parameter values and textures. Instances of one template share the
//             template's pipelines; only the parameter block and the texture set differ.
//   prepare   the renderer's batch call: for N materials in one pass it gets pipeline + parameter bytes + texture
//             bindings + a sort key each. The renderer never knows what a material is.
//
// Every call is for the main thread. Shaders compile in shaders.dll's jobs, material files load in jobs on
// threads.dll; their results are applied in pump() (and, for shaders, in IShaders::pump()).
//
// ===========================================================================================================
// SLOT CONVENTION (fixed; every material shader and every renderer / lighting module follows it)
//
// Register spaces are the ones of shader_types.hpp: vertex textures space0, vertex uniforms space1,
// fragment textures space2, fragment uniforms space3. HLSL of the blocks: assets/shaders/material_common.hlsli
// (view, object, bones) and material_light2d.hlsli (2D lights). C++ mirrors: the Material*Block_t structs below
// (same layout, float4 / float4x4 only, no padding).
//
//   stage     slot        what                                   pushed / bound by       C++ mirror
//   vertex    b0          view block                             the renderer (per view)  MaterialViewBlock_t
//   vertex    b1          object block (per draw)                the renderer             MaterialObjectBlock_t
//   vertex    b2          bones (ZIGZAG_SKINNED variant only)    the renderer             MaterialBoneBlock_t
//   vertex    b3          the last frame (ZIGZAG_PASS_MOTION only)       the renderer             MaterialMotionBlock_t
//   fragment  b0          view block (same bytes as vertex b0)   the renderer             MaterialViewBlock_t
//   fragment  b1          material parameters                    materials.dll (prepare)  (per template)
//   fragment  b2 (3D)     lights: lighting.dll, see i_lighting.hpp; HLSL in assets/shaders/lighting.hlsli
//   fragment  b2 (2D)     2D lights                              render2d.dll             MaterialLight2DBlock_t
//   fragment  b3          reserved (renderer / postfx)
//   fragment  t0..t7      material textures, in the template's   materials.dll (prepare)
//                         texture order (texture i = t<i>/s<i>)
//   fragment  t7          only for a template with state.sceneDepth: the opaque scene's linear view depth (R32F),
//                         bound by the renderer over the "very far" texture prepare() puts there. Such a
//                         template names at most 7 textures; every other template keeps all 8
//   fragment  t8..t15     lighting.dll (shadow atlas at t8 ...; see i_lighting.hpp)
//   vertex    t0..        not used by materials (renderer)
//   storage buffers       never used by materials: vertex ones belong to the renderer, fragment ones to lighting
//
// - The renderer pushes the view block to vertex b0 AND fragment b0 for every pass, every material: every material
//   shader declares it in both stages (an HLSL block that is declared stays in the bytecode).
// - A shader that declares a block must be given it: lit / rim / sky include lighting.hlsli, so a 3D colour pass
//   always lets lighting.dll bind its block and textures before drawing them; sprite_lit is given
//   MaterialLight2DBlock_t by render2d.
// - Texture slots below the fragment shader's sampler count that are neither a material texture nor a lighting
//   slot (t8..) are filled by prepare() with a white texture, so the renderer binds only t8.. itself.
//
// Vertex inputs the built-in templates read (the MaterialPassDesc_t vertex layout must provide them):
//   mesh templates (lit, rim, unlit, fallback, error):
//     location 0 float3 position, 1 float3 normal, 2 float2 uv                            (32-byte kPosNormalUv)
//     ZIGZAG_SKINNED: + 3 joints (kUByte4Norm: joint = round(x * 255)), 4 float4 weights  (52-byte kPosNormalUvSkin)
//     ZIGZAG_INSTANCED: + 8, 9, 10, 11 float4 = the columns of the model matrix, per instance (replaces object b1)
//   sprite templates (sprite, sprite_lit): 0 float3 position (world), 1 float2 uv, 2 float4 colour (kUByte4Norm or
//     kFloat4). Vertices are already in world space; the sprite shaders read no object block, but the stand-in
//     materials (fallback / error) do: a 2D pass pushes an identity MaterialObjectBlock_t to vertex b1 once.
//   sky: no vertex input (bufferCount 0); a full-screen triangle from the vertex index: draw(3, 1, 0).
//
// Defines a material shader is compiled with (besides ZIGZAG_VERTEX / ZIGZAG_FRAGMENT from the compiler):
//   ZIGZAG_PASS_COLOR / ZIGZAG_PASS_DEPTH / ZIGZAG_PASS_SHADOW / ZIGZAG_PASS_SURFACE / ZIGZAG_PASS_MOTION   the pass kind
//   ZIGZAG_SKINNED, ZIGZAG_INSTANCED                             the variant flags
//   ZIGZAG_ALPHA_TEST                                            the template's queue is kAlphaTest
//   ZIGZAG_SCENE_DEPTH                                           state.sceneDepth, fragment stage of the colour pass
//   + MaterialsDesc_t::defines (ILighting::shaderDefines()) + the template's own defines
//
// Colours: a kColor parameter is entered as sRGB (artist colour, like today's MaterialDesc_t::baseColor) and
// packed linear (rgb ^ 2.2, alpha unchanged). Every other type is packed as given. The fog colour in the view block
// is linear.
// ===========================================================================================================

template <typename Tag>
struct MaterialsHandle_t {
    uint32_t index = 0;
    uint32_t generation = 0;  // 0: invalid

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    [[nodiscard]] constexpr explicit operator bool() const { return valid(); }
    friend constexpr bool operator==(const MaterialsHandle_t&, const MaterialsHandle_t&) = default;
};

struct MaterialInstanceTag_t;
struct MaterialTemplateTag_t;
struct MaterialPassTag_t;
// Index + generation: a destroyed material's id never resolves again (calls with it do nothing / return false).
using MaterialId_t = MaterialsHandle_t<MaterialInstanceTag_t>;
using MaterialTemplateId_t = MaterialsHandle_t<MaterialTemplateTag_t>;
using MaterialPassId_t = MaterialsHandle_t<MaterialPassTag_t>;

inline constexpr uint32_t kMaterialMaxTextures = 8;        // t0..t7
inline constexpr uint32_t kMaterialMaxParameters = 64;
inline constexpr uint32_t kMaterialFirstLightingTextureSlot = 8;  // fragment t8..t15: lighting.dll
inline constexpr uint32_t kMaterialSceneDepthSlot = 7;      // fragment, only with MaterialRenderState_t::sceneDepth
inline constexpr uint32_t kMaterialViewSlot = 0;           // vertex and fragment
inline constexpr uint32_t kMaterialObjectSlot = 1;          // vertex
inline constexpr uint32_t kMaterialBoneSlot = 2;            // vertex
inline constexpr uint32_t kMaterialMotionSlot = 3;          // vertex, kMotion pass
inline constexpr uint32_t kMaterialParameterSlot = 1;       // fragment
inline constexpr uint32_t kMaterialLightSlot = 2;           // fragment
inline constexpr uint32_t kMaterialMaxLights2D = 16;
inline constexpr uint32_t kMaterialMaxBones = 128;

// ---------------------------------------------------------------------------
// Frame-wide blocks the material shaders read. Owned and pushed by the renderer / lighting / render2d; listed
// here because they are the contract between them and every material shader.
// ---------------------------------------------------------------------------
struct MaterialViewBlock_t {           // vertex b0 + fragment b0
    glm::mat4 viewProjection{1.0f};
    glm::mat4 invViewProjection{1.0f};
    glm::vec4 cameraPosition{0.0f};    // xyz: camera, w: time in seconds
    glm::vec4 fog{0.0f};               // rgb: fog colour (linear; today's horizon colour), a: density (0: no fog)
    glm::vec4 viewport{0.0f};          // xy: target size in pixels, zw: 1 / size
};

struct MaterialObjectBlock_t {         // vertex b1
    glm::mat4 model{1.0f};
};

struct MaterialBoneBlock_t {           // vertex b2, ZIGZAG_SKINNED: node world * inverse bind; unused = identity
    std::array<glm::mat4, kMaterialMaxBones> bones{};
};

// vertex b3 in the kMotion pass. Without ZIGZAG_SKINNED the shader declares everything before `previousBones`, and only
// kMaterialMotionBytes are pushed.
struct MaterialMotionBlock_t {
    glm::mat4 steadyViewProjection{1.0f};  // this frame without the jitter
    glm::mat4 steadyInvViewProjection{1.0f};
    MaterialViewBlock_t previousView;      // the last frame without the jitter, with its camera and time
    glm::mat4 previousModel{1.0f};
    MaterialBoneBlock_t previousBones;
};
inline constexpr uint32_t kMaterialMotionBytes = offsetof(MaterialMotionBlock_t, previousBones);

struct MaterialLight2D_t {
    glm::vec4 positionRadius{0.0f};    // xy: position (world), z: height above the sprites, w: radius
    glm::vec4 colorIntensity{0.0f};    // rgb: colour * intensity (linear)
};

struct MaterialLight2DBlock_t {        // fragment b2 in 2D passes (render2d.dll)
    glm::vec4 ambient{1.0f};           // rgb: ambient colour (linear)
    glm::vec4 counts{0.0f};            // x: light count
    std::array<MaterialLight2D_t, kMaterialMaxLights2D> lights{};
};

static_assert(sizeof(MaterialViewBlock_t) == 176);
static_assert(sizeof(MaterialObjectBlock_t) == 64);
static_assert(sizeof(MaterialBoneBlock_t) == 8192);
static_assert(kMaterialMotionBytes == 368 && sizeof(MaterialMotionBlock_t) == 368 + 8192);
static_assert(sizeof(MaterialLight2DBlock_t) == 32 + kMaterialMaxLights2D * 32);

// ---------------------------------------------------------------------------
// Templates
// ---------------------------------------------------------------------------
enum class EMaterialParamType : uint8_t { kFloat, kVec2, kVec3, kVec4, kColor, kInt, kBool };

// The 1x1 texture an unset texture slot gets.
enum class EMaterialTextureDefault : uint8_t {
    kWhite,       // 255, 255, 255, 255
    kBlack,       // 0, 0, 0, 255
    kFlatNormal,  // 128, 128, 255, 255: decodes to (0, 0, 1) with n = v * 255 / 127 - 128 / 127
};

// Draw order group; the renderer draws the queues in this order. kTransparent is sorted back to front by the
// renderer, the others by sort key.
enum class EMaterialQueue : uint8_t { kBackground, kOpaque, kAlphaTest, kTransparent, kOverlay };

// kSurface: normal, roughness and reflectance of the opaque and alpha-tested materials, for post effects
// (MaterialTemplateDesc_t::surface). kMotion: where the same materials were one frame ago (MaterialTemplateDesc_t::motion).
enum class EMaterialPass : uint8_t { kColor, kDepth, kShadow, kSurface, kMotion };
inline constexpr std::size_t kMaterialPassCount = 3;  // entries of MaterialTemplateDesc_t::passes: kColor, kDepth, kShadow

// Shader features a draw needs; each combination is a shader variant (defines) with its own pipelines.
enum class EMaterialVariant : uint8_t {
    kNone = 0,
    kSkinned = 1,    // ZIGZAG_SKINNED: joints + weights inputs, bones at vertex b2
    kInstanced = 2,  // ZIGZAG_INSTANCED: model matrix per instance at locations 8..11
};
inline constexpr std::size_t kMaterialVariantCount = 4;

[[nodiscard]] constexpr EMaterialVariant operator|(EMaterialVariant a, EMaterialVariant b) {
    return static_cast<EMaterialVariant>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

[[nodiscard]] constexpr bool hasFlag(EMaterialVariant value, EMaterialVariant flag) {
    return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flag)) != 0;
}

struct MaterialParamDesc_t {
    std::string name;  // = the member name in the shader's material block (fragment b1)
    EMaterialParamType type = EMaterialParamType::kFloat;
    glm::vec4 defaultValue{0.0f};  // the first components are used; kInt / kBool: x (bool: x != 0)
};

struct MaterialTextureDesc_t {
    std::string name;  // texture i of the list is fragment t<i> / s<i>
    EMaterialTextureDefault defaultTexture = EMaterialTextureDefault::kWhite;
};

struct MaterialRenderState_t {
    EGpuBlend blend = EGpuBlend::kNone;  // colour pass only
    bool depthTest = true;
    bool depthWrite = true;              // colour pass; the depth and shadow passes always write
    EGpuCompare depthCompare = EGpuCompare::kLess;
    EGpuCullMode cull = EGpuCullMode::kBack;
    EMaterialQueue queue = EMaterialQueue::kOpaque;
    bool castShadow = true;              // false: the material is skipped in shadow passes
    // The shader reads the depth of the opaque scene (sceneDepth() in material_common.hlsli). Only for the
    // kTransparent and kOverlay queues, with at most 7 textures. Costs the view a full-screen pass when drawn.
    bool sceneDepth = false;
};

// The shader of one pass: "material_lit" = shaders/material_lit.hlsl. shader == "": the template does not draw
// in that pass (prepare() gives kSkipped).
struct MaterialShaderDesc_t {
    std::string shader;
    std::string vertexEntry = "vertex_main";
    std::string fragmentEntry = "fragment_main";
    std::vector<ShaderDefine_t> defines;
};

struct MaterialTemplateDesc_t {
    std::string name;  // unique; createTemplate() with a name in use fails
    std::array<MaterialShaderDesc_t, kMaterialPassCount> passes;  // by EMaterialPass
    std::vector<MaterialParamDesc_t> parameters;  // at most kMaterialMaxParameters
    std::vector<MaterialTextureDesc_t> textures;  // at most kMaterialMaxTextures
    MaterialRenderState_t state;
    // The shader of the kSurface pass: its fragment entry returns surfaceOutput() of material_common.hlsli and may read the
    // parameters and textures above, but no lights. Only a material that is opaque or alpha tested, writes depth and does
    // not blend draws in that pass. "": the engine draws the colour pass's vertex shader with the normal of each triangle,
    // roughness 1 and unknown reflectance; an alpha-tested material is then missing there (its holes are not known). The
    // log says so once per template.
    MaterialShaderDesc_t surface;
    // The vertex shader of the kMotion pass, for a colour vertex shader that does more than put the mesh where its transform and
    // bones say: it sways with the time, or gives the clip position a field of view of its own. The file of the colour pass with
    // ZIGZAG_MOTION_VERTEX at its end (material_common.hlsli), .vertexEntry = "vertex_motion" and the same defines; fragmentEntry
    // is not used. Then every draw of the material is in that pass. "": the engine uses the transform and the bones of
    // draws with a DrawItem_t::motionId, and where that is not where the material drew, the motion of the camera stays.
    MaterialShaderDesc_t motion;
};

enum class EMaterialTemplateState : uint8_t {
    kReady,    // the description is known (shaders may still be compiling)
    kLoading,  // a material file is being read; its instances draw the fallback
    kFailed,   // the material file could not be read or parsed; its instances draw the error material
};

struct MaterialTemplateInfo_t {
    std::string name;
    std::string file;   // "" for a template made in code
    EMaterialTemplateState state = EMaterialTemplateState::kFailed;
    uint32_t revision = 0;  // goes up each time the description changes (first load, hot reload)
    std::string error;
    MaterialTemplateDesc_t desc;
};

// ---------------------------------------------------------------------------
// Passes: what the renderer draws into. Registered once; pipelines are cached per (template, pass, variant).
// ---------------------------------------------------------------------------
struct MaterialPassDesc_t {
    std::string name;  // debug names of the pipelines
    EMaterialPass kind = EMaterialPass::kColor;
    GpuVertexLayout_t vertexLayout;  // what the renderer binds; must match the variant it prepares with
    EGpuTopology topology = EGpuTopology::kTriangleList;
    bool frontCounterClockwise = true;
    uint32_t colorTargetCount = 1;   // depth and shadow passes: usually 0
    std::array<EGpuFormat, kGpuMaxColorTargets> colorFormats{};
    EGpuFormat depthFormat = EGpuFormat::kUndefined;
    float depthBiasConstant = 0.0f;  // shadow passes
    float depthBiasSlope = 0.0f;
    float depthBiasClamp = 0.0f;
};

// ---------------------------------------------------------------------------
// prepare() output
// ---------------------------------------------------------------------------
enum class EMaterialStatus : uint8_t {
    kReady,     // the material's own pipeline
    kFallback,  // its shader is still compiling (or its file loading): flat grey unlit
    kError,     // its shader / file / pipeline failed: magenta, reason in lastError(material)
    kSkipped,   // the material does not draw in this pass (no shader for it, transparent in a depth / shadow pass,
                // castShadow false in a shadow pass): do not draw
    kInvalid,   // stale or invalid id: do not draw
};

struct MaterialTextureBinding_t {
    EShaderStage stage = EShaderStage::kFragment;
    uint32_t slot = 0;
    GpuTextureHandle_t texture;
    GpuSamplerHandle_t sampler;
};

// For a material in one pass. Draw when pipeline is valid (a fallback or error pipeline may still be compiling
// itself: then it is invalid too). The pointers stay valid until the material is changed or destroyed, its
// template is reloaded, or shutdown(); prepare() itself never invalidates the results of another prepare().
struct PreparedMaterial_t {
    GpuPipelineHandle_t pipeline;
    // setUniformBytes(parameterStage, parameterSlot, {parameters, parameterSize}); size 0: nothing to push.
    const std::byte* parameters = nullptr;
    uint32_t parameterSize = 0;
    EShaderStage parameterStage = EShaderStage::kFragment;
    uint32_t parameterSlot = kMaterialParameterSlot;
    // bindTexture(stage, slot, texture, sampler) for each.
    std::span<const MaterialTextureBinding_t> textures;
    // Sort ascending to batch: queue (bits 61..63), pipeline (40..60), texture set (20..39), instance (0..19).
    // Materials with equal bits 40..63 share a pipeline; equal bits 20..63 share pipeline and textures.
    uint64_t sortKey = 0;
    EMaterialQueue queue = EMaterialQueue::kOpaque;
    EMaterialStatus status = EMaterialStatus::kInvalid;
    bool ready = false;  // status == kReady
    bool sceneDepth = false;  // the renderer binds its scene depth to fragment kMaterialSceneDepthSlot after `textures`
    bool ownMotion = false;   // kMotion pass, ready: MaterialTemplateDesc_t::motion is set, so draws that stand still can move too
};

struct MaterialsDesc_t {
    IGraphics* graphics = nullptr;  // required, initialized
    IShaders* shaders = nullptr;    // required, initialized
    IVars* vars = nullptr;          // optional: mat_hot_reload (bool, on), mat_anisotropy (float 1..16, 8; read here)
    // Added to every material shader compile: the host passes ILighting::shaderDefines() here (materials never
    // know lighting.dll), plus anything else every material shader must see.
    std::vector<ShaderDefine_t> defines;
};

struct MaterialsStats_t {
    uint32_t templates = 0;
    uint32_t instances = 0;
    uint32_t passes = 0;
    uint32_t pipelines = 0;   // pipeline cache entries (template x pass x variant), alive
    uint32_t variants = 0;    // distinct shaders requested from IShaders
    uint32_t compiling = 0;   // cache entries waiting for a shader
    uint32_t failed = 0;      // cache entries that failed
    uint64_t fileReloads = 0; // material files applied again after a change
};

class IMaterials {
public:
    virtual ~IMaterials() = default;

    // --- lifecycle ---
    // Creates the default textures and sampler and the built-in templates, and requests the fallback / error
    // shaders. Calling it again starts over (every id is forgotten). false: a missing interface or a GPU error.
    [[nodiscard]] virtual bool initialize(const MaterialsDesc_t& desc) = 0;
    virtual void shutdown() = 0;  // destroys every GPU object this module made
    [[nodiscard]] virtual const char* lastError() const = 0;
    // Main thread, once per frame after IShaders::pump(): builds the pipelines whose shaders have arrived and
    // applies changed material files (hot reload).
    virtual void pump() = 0;

    // --- templates ---
    // Built-in templates (see docs/materials.md for parameters and textures):
    //   lit         metallic-roughness on today's lighting: base_color, emissive, metallic, roughness, specular,
    //               occlusion_strength, normal_scale, alpha_cutoff, grid_strength; base_color_map, normal_map,
    //               metallic_roughness_map, occlusion_map
    //   rim         lit + body gradient and fresnel rim light (rim_amount): characters
    //   unlit       base_color, emissive, alpha_cutoff; base_color_map
    //   sprite      color, alpha_cutoff; sprite_map. Alpha blended, no depth write, transparent queue
    //   sprite_lit  sprite + normal_map, lit by the 2D light block
    //   sky         tint; full-screen sky from lighting.hlsli, background queue
    // Invalid id: a bad description (no colour shader, too many parameters or textures, a name in use).
    [[nodiscard]] virtual MaterialTemplateId_t createTemplate(const MaterialTemplateDesc_t& desc) = 0;
    // A material file (JSON, docs/materials.md), read in a job through files.dll and watched for changes. Returns
    // at once; until the file is read the template is kLoading (instances draw the fallback). The same path twice
    // gives the same id. Invalid id: not a safe relative path.
    [[nodiscard]] virtual MaterialTemplateId_t loadTemplate(std::string_view file) = 0;
    // By name (built-in, created or loaded). Invalid id: none.
    [[nodiscard]] virtual MaterialTemplateId_t findTemplate(std::string_view name) const = 0;
    [[nodiscard]] virtual MaterialTemplateInfo_t templateInfo(MaterialTemplateId_t id) const = 0;

    // --- passes ---
    [[nodiscard]] virtual MaterialPassId_t registerPass(const MaterialPassDesc_t& desc) = 0;

    // --- instances ---
    // Invalid id: the template id is stale.
    [[nodiscard]] virtual MaterialId_t create(MaterialTemplateId_t templateId) = 0;
    virtual void destroy(MaterialId_t material) = 0;  // stale: no-op
    [[nodiscard]] virtual bool alive(MaterialId_t material) const = 0;
    [[nodiscard]] virtual MaterialTemplateId_t templateOf(MaterialId_t material) const = 0;
    // false: stale id, unknown name or a parameter of another type. setVec takes kVec2 / kVec3 / kVec4 (the
    // first components); setColor takes kColor (sRGB) ; setFloat kFloat; setInt kInt; setBool kBool.
    virtual bool setFloat(MaterialId_t material, std::string_view name, float value) = 0;
    virtual bool setVec(MaterialId_t material, std::string_view name, const glm::vec4& value) = 0;
    virtual bool setColor(MaterialId_t material, std::string_view name, const glm::vec4& srgb) = 0;
    virtual bool setInt(MaterialId_t material, std::string_view name, int32_t value) = 0;
    virtual bool setBool(MaterialId_t material, std::string_view name, bool value) = 0;
    // Back to the template's default (which follows hot reloads of the template).
    virtual bool reset(MaterialId_t material, std::string_view name) = 0;
    // Invalid texture: back to the template's default texture. Invalid sampler: the material sampler (repeat,
    // linear, mat_anisotropy). The texture is the caller's; it must outlive its use.
    virtual bool setTexture(MaterialId_t material, std::string_view name, GpuTextureHandle_t texture,
                            GpuSamplerHandle_t sampler = {}) = 0;
    // Why the material draws the error material (shader errors with file and line, file errors), else "".
    [[nodiscard]] virtual std::string lastError(MaterialId_t material) const = 0;

    // --- for renderers: one call per batch, never per object ---
    // out.size() must be >= materials.size(); out[i] belongs to materials[i]. Pipelines are created here on first
    // use (main thread), shaders requested from IShaders on first use.
    virtual void prepare(std::span<const MaterialId_t> materials, MaterialPassId_t pass, EMaterialVariant variant,
                         std::span<PreparedMaterial_t> out) = 0;
    // The description the material's pipeline for (pass, variant) is created with (shader handles as they are now,
    // possibly invalid). Default description for a stale id or pass. Tools and tests.
    [[nodiscard]] virtual GpuPipelineDesc_t describe(MaterialId_t material, MaterialPassId_t pass,
                                                     EMaterialVariant variant) const = 0;

    [[nodiscard]] virtual MaterialsStats_t stats() const = 0;
};

inline constexpr char kMaterialsInterface[] = "Materials001";

}  // namespace zigzag
