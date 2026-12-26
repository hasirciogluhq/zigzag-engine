#pragma once

#include "engine/interface/graphics_types.hpp"
#include "engine/interface/sun_shadow.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <glm/ext/vector_float2.hpp>
#include <glm/ext/vector_uint2.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

class IGraphics;
class IPostFx;
class IShaders;
class IVars;
struct PostRenderDesc_t;

// postfx.dll interface: the image after the scene, for the 3D and the 2D renderer alike. A stack per camera holds
// an ordered list of effects (built-in and custom), each with an enabled flag and typed parameters; volumes override
// parameters by camera position; render() runs the enabled effects from an HDR input into an output.
//
// Order of use (main thread only, like IGraphics):
//   initialize -> createStack -> set* / createVolume -> every frame: pump() (after IShaders::pump()), then
//   render({stack, input, ...}) at the place in the frame where the image is finished -> shutdown
//
// Effects are named by strings (kPostBloom ..., or the name a custom effect was registered with); parameters too.
// A new stack holds every effect, all disabled, in the default order; with nothing enabled render() copies the
// input. Colours are linear (not sRGB). See docs/postfx.md for every effect and its parameters.

struct PostStackId_t {
    uint32_t index = 0;
    uint32_t generation = 0;  // 0: invalid

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    friend constexpr bool operator==(const PostStackId_t&, const PostStackId_t&) = default;
};

struct PostVolumeId_t {
    uint32_t index = 0;
    uint32_t generation = 0;  // 0: invalid

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    friend constexpr bool operator==(const PostVolumeId_t&, const PostVolumeId_t&) = default;
};

// Built-in effects, in their default order.
inline constexpr char kPostDepthOfField[] = "dof";
inline constexpr char kPostBloom[] = "bloom";
inline constexpr char kPostExposure[] = "exposure";
inline constexpr char kPostTonemap[] = "tonemap";
inline constexpr char kPostGrading[] = "grading";
inline constexpr char kPostOutline[] = "outline";
inline constexpr char kPostFxaa[] = "fxaa";
inline constexpr char kPostPixelate[] = "pixelate";
inline constexpr char kPostPalette[] = "palette";
inline constexpr char kPostChromatic[] = "chromatic";
inline constexpr char kPostCrt[] = "crt";
inline constexpr char kPostVignette[] = "vignette";
inline constexpr char kPostGrain[] = "grain";

inline constexpr uint32_t kPostMaxParams = 63;   // non-texture parameters of one effect (one float4 each)
inline constexpr uint32_t kPostMaxTextures = 4;  // texture parameters of one effect (t2..t5)
inline constexpr uint32_t kPostMaxPrePasses = 32;  // pre-passes of one custom effect
inline constexpr uint32_t kPostMaxPassImages = 8;  // pre-pass images one pass reads (t7..t14)

// What the effects of the stage kLight make, under this name (PostPassDesc_t::publish): how much light reaches each pixel, r
// ambient, g the first directional light (1: all of it).
inline constexpr char kPostLightOcclusion[] = "light_occlusion";

// kVec4 and kColor both hold a glm::vec4; a colour is linear rgba.
enum class EPostParamType : uint8_t { kFloat, kInt, kVec4, kColor, kTexture };

// The order of the alternatives is fixed: float, int, vec4 (kVec4 and kColor), texture.
using PostValue_t = std::variant<float, int, glm::vec4, GpuTextureHandle_t>;

struct PostParamDesc_t {
    std::string name;
    EPostParamType type = EPostParamType::kFloat;
    PostValue_t defaultValue{0.0f};  // must hold the alternative of `type` (a texture: an invalid handle = white)
};

enum class EPostPlace : uint8_t { kBefore, kAfter };

// What the renderer must prepare for an effect; IPostFx::needs() gives the union of the effects that would run, so nothing
// is prepared for effects that are off. IRenderer prepares kSurface, and for views with a
// ViewDesc_t::historyId kMotion and kJitter.
enum class EPostNeed : uint8_t {
    kNone = 0,
    // Normal, roughness and reflectance per pixel of the opaque scene, in every pass of the effect: "postfx_surface.hlsli".
    kSurface = 1 << 0,
    // Where the point under each pixel was one frame ago, in every pass of the effect: "postfx_motion.hlsli".
    kMotion = 1 << 1,
    kJitter = 1 << 2,   // the picture moves by less than a pixel each frame
    // The scene picture before its transparent draws, text and lines, in every pass of the effect: "postfx_opaque.hlsli".
    kOpaque = 1 << 3,
};

[[nodiscard]] constexpr EPostNeed operator|(EPostNeed a, EPostNeed b) {
    return static_cast<EPostNeed>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

[[nodiscard]] constexpr bool hasFlag(EPostNeed value, EPostNeed flag) {
    return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flag)) != 0;
}

struct PostNeeds_t {
    EPostNeed flags = EPostNeed::kNone;
    // The largest of the effects with kJitter; 0: no jitter. IRenderer takes more, up to 255, for a scene picture smaller than
    // the output: as many for each pixel of the output as without it.
    uint32_t jitterSamples = 0;
    // An effect of the stage kLight would run in renderLight(), which needs the depth and the surface image before the scene
    // is lit. `flags` leaves these effects out.
    bool light = false;
};

// The size an effect draws the picture at.
enum class EPostStage : uint8_t {
    kOutput,  // the size of the output. The first of them enlarges a smaller scene picture
    kScene,   // the size of the scene picture (PostRenderDesc_t::input), before it is enlarged. Must run before every
              // enabled kOutput effect that draws; one that does not is skipped, and lastError() names both once
    // Before the scene is lit, in renderLight(): there is no picture yet (t0 is white), only depth and the surface image.
    // `imagesOnly`, needs nothing but kSurface, and publishes kPostLightOcclusion or an image that a later kLight effect reads.
    // It may read kPostLightOcclusion too: that is what the effect before it made.
    kLight,
};

// What a pre-pass's setup function sees.
struct PostPassContext_t {
    glm::uvec2 inputSize{0};   // the colour the effect reads (t0)
    glm::uvec2 outputSize{0};  // the image this pass draws
    int quality = 1;           // postfx_quality
    const IPostFx* postfx = nullptr;  // value(stack, ...) gives the parameters of this render(), volumes blended in
    PostStackId_t stack;
    const PostRenderDesc_t* frame = nullptr;  // the render() argument: time, matrices, camera
    // The images the pass reads: its pre-pass images (t7 on), the surface (with kSurface), the motion (with kMotion), the opaque
    // picture (with kOpaque), PostEffectDesc_t::reads, then the kept images. 0 x 0: a pass that was skipped.
    std::span<const glm::uvec2> imageSizes;
    bool historyValid = false;  // the kept images hold the last frame (postHistoryValid() in the shader)
    // The name the running effect was registered with, for value(): one setup function serves the same effect registered
    // several times. Valid inside the call.
    std::string_view effect;
};
// Fills the pass's own uniform block, bound at b1 in place of the parameters. `block` (kGpuMaxUniformBytes, all 0) follows
// the HLSL layout. (A compute pass has both: its own block is the one of any other name, "postfx_compute.hlsli".) Returns the bytes used; 0: the pass is skipped. Called on the main thread inside render().
using PostPassSetupFn = uint32_t (*)(const PostPassContext_t& context, std::span<std::byte> block, void* user);

// A pass that runs before a custom effect's own pass and draws an image for it: a smaller copy of the scene, a depth
// pyramid, a colour table. It sees the bindings of the effect itself and images of the pre-passes before it. The image of a
// skipped pass is white for the passes that read it, and is not published.
struct PostPassDesc_t {
    std::string shader;  // "": the effect's shader file
    std::string entry = "fragment_main";
    // The image size. 0: the frame's input size (see sourceSize), rounded up to a power of two when `powerOfTwo` is set, then halved
    // `halvings` times (at least 1 pixel), see also widthHalvings.
    uint32_t width = 0;
    uint32_t height = 0;
    bool powerOfTwo = false;
    uint32_t halvings = 0;
    // A colour format the device can draw into. kUndefined: RGBA16F. 32 bit float images are bound without filtering.
    EGpuFormat format = EGpuFormat::kUndefined;
    // The pre-passes whose images it reads, from t7 on in this order. Empty: all before it.
    std::vector<uint32_t> images;
    std::string publish;  // effects that run later read the image under this name (PostEffectDesc_t::reads); "": nobody
    PostPassSetupFn setup = nullptr;
    void* user = nullptr;  // handed to setup
    // The image stays until the next frame of this view (PostRenderDesc_t::historyId), where every pass of the effect
    // reads it as postKept<n> ("postfx_inputs.hlsli"), n counting the kept passes of the effect. It is dropped when the
    // size changes, when the pass or the effect does not run in a frame of the view, and 3 frames after the view is gone.
    bool keep = false;
    // `entry` is a compute shader (EShaderKind::kCompute) that writes every pixel of the image: "postfx_compute.hlsli". It
    // runs in as many thread groups as the image needs. Refused on a device without GpuCaps_t::compute, and with a format
    // the device cannot write.
    bool compute = false;
    uint32_t depth = 1;  // > 1: a 3D image with this many slices (compute only, cannot be published)
    // Sizes count from the picture the effect receives (t0) in place of the frame's input. They differ when an effect before
    // it has already enlarged a smaller scene: a pass that filters the finished picture sets this, or it gets softer.
    bool sourceSize = false;
    // Further halvings of one side, on top of `halvings`: a blur along x may read an image that is small only in y.
    uint32_t widthHalvings = 0;
    uint32_t heightHalvings = 0;
    // Sizes count from the output of render(), before every other choice above: a pass that enlarges a smaller scene picture
    // itself, or keeps an image of the size the picture will have.
    bool outputSize = false;
};

// An image that another effect publishes (PostPassDesc_t::publish).
struct PostReadDesc_t {
    std::string image;
    // Every channel of the 1x1 image that is bound when nobody published it before this effect in this render(): the
    // publisher is off, was skipped or runs later. The largest finite half float is 65504.
    float fallback = 1.0f;
    bool optional = false;  // that no registered effect publishes the image is fine: the fallback without a message
};

// A custom effect: one full-screen fragment shader. It includes "postfx_common.hlsli" and follows its bindings
// (t0 colour, t1 depth, t2.. texture parameters, b1 the parameters as float4s in declaration order) and returns
// postOutput(colour).
struct PostEffectDesc_t {
    std::string name;    // unique among all effects
    std::string shader;  // "my_effect" = shaders/my_effect.hlsl (through IShaders)
    std::string entry = "fragment_main";
    std::vector<PostParamDesc_t> parameters;
    bool requiresDepth = false;  // skipped in a frame without depth (otherwise t1 is white = far)
    // Where it goes in the default order and in every existing stack. relativeTo "": the start (kBefore) or the
    // end (kAfter).
    EPostPlace place = EPostPlace::kBefore;
    std::string relativeTo = kPostTonemap;
    // The shader also includes "postfx_sun.hlsli": the sun and its shadow atlas for the view being drawn (t6 and b2,
    // on top of the effect's own textures and parameters), e.g. for fog that the sun lights. false: nothing is bound.
    bool sunShadow = false;
    // Run in this order, only in a frame where the effect runs. Their images are at t7 on ("postfx_passes.hlsli").
    std::vector<PostPassDesc_t> prePasses;
    // The shaders also include "postfx_view.hlsli": the matrices of the view being drawn and of its last frame, the jitter (b3).
    bool viewMatrices = false;
    // The pre-passes whose images the effect's own pass reads, from t7 on in this order. Empty: all of them.
    std::vector<uint32_t> images;
    // Images of effects that ran before this one: postRead<n> in "postfx_inputs.hlsli", in every pass of the effect. They
    // are bound after the pre-pass images. When several effects publish a name, the last one before this effect counts.
    std::vector<PostReadDesc_t> reads;
    // Only the pre-passes run and the picture goes on unchanged; `entry` is not used. The effect runs only when an enabled
    // effect after it reads one of its images.
    bool imagesOnly = false;
    EPostNeed needs = EPostNeed::kNone;  // what the renderer must prepare
    EPostStage stage = EPostStage::kOutput;
    uint32_t jitterSamples = 8;  // with kJitter: positions before the pattern repeats, at least 1
};

enum class EPostVolumeShape : uint8_t {
    kGlobal,  // everywhere
    kBox,     // axis-aligned: center +- halfExtents
    kSphere,  // center, radius
};

// The weight at a position is 1 inside the shape and falls linearly to 0 over blendDistance outside it, times
// `weight`. Volumes apply from low to high priority (equal priority: creation order), each blending its overrides
// onto the result so far by its weight: floats and vectors are interpolated; ints, textures and enabled flags
// switch when the weight reaches 0.5.
struct PostVolumeDesc_t {
    EPostVolumeShape shape = EPostVolumeShape::kGlobal;
    glm::vec3 center{0.0f};
    glm::vec3 halfExtents{1.0f};
    float radius = 1.0f;
    float blendDistance = 0.0f;
    float weight = 1.0f;  // 0..1
    int priority = 0;
};

struct PostCamera_t {
    glm::vec3 position{0.0f};  // picks the volumes
    // For effects that read depth: depth 0..1 (not reversed) between these planes.
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;
    bool orthographic = false;
};

struct PostRenderDesc_t {
    PostStackId_t stack;  // stale or invalid: the input is copied
    GpuTextureHandle_t input;  // colour (HDR), sampled; any size (it is scaled to the output)
    GpuTextureHandle_t depth;  // optional: sampled depth of the same view
    // Invalid: this frame's swapchain image (IGraphics::currentFrame()); written sRGB-encoded when its format does
    // not encode by itself. A texture: a colour target; its size is the output size.
    GpuTextureHandle_t output;
    bool encodeSrgb = false;  // texture outputs only: write sRGB-encoded values into a non-sRGB format
    float time = 0.0f;  // seconds; film grain is a function of it (the same time gives the same grain)
    PostCamera_t camera;
    // For effects with PostEffectDesc_t::sunShadow or viewMatrices (IRenderer fills them): this view's sun, while the atlas still holds
    // this view's shadows, and the matrices the depth was drawn with.
    SunShadow_t sun;
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    // For effects with PostEffectDesc_t::needs, viewMatrices ("postfx_view.hlsli") and for setup functions. IRenderer fills them.
    GpuTextureHandle_t surface;  // of the size of `input`, as "postfx_surface.hlsli" reads it. Invalid: nothing was drawn
    // Of the size of `input`, as "postfx_motion.hlsli" reads it: uv now minus uv one frame ago, without the jitter. Invalid:
    // nothing moved.
    GpuTextureHandle_t motion;
    // What the last frame of this view was drawn with; those of this frame while historyValid is false. Both projections
    // contain the jitter of their frame.
    glm::mat4 previousView{1.0f};
    glm::mat4 previousProjection{1.0f};
    glm::vec2 jitter{0.0f};  // how far the picture was moved: pixels of the scene picture, +x right, +y down
    glm::vec2 previousJitter{0.0f};
    float deltaSeconds = 0.0f;  // since the last frame of this view
    // Whose kept images (PostPassDesc_t::keep) these are: the same number each frame for the same camera, rendered once per
    // frame and stack. 0: nothing is kept.
    uint32_t historyId = 0;
    bool historyValid = false;  // false: the first frame, or the camera jumped: images of the last frame are not read
    // Of the size of `input`: the picture before its transparent draws, for effects with kOpaque. Invalid: `input`, nothing
    // transparent was drawn. IRenderer fills it.
    GpuTextureHandle_t opaque;
    uint32_t historyFrames = 0;  // frames of this view before this one, for patterns that change with every frame
};

struct PostFxDesc_t {
    // nullptr: stacks, volumes and resolve work, render() does nothing (tools, tests without a GPU).
    IGraphics* graphics = nullptr;
    // nullptr: no shader is ever ready; render() copies.
    IShaders* shaders = nullptr;
    // postfx_enable, postfx_quality and postfx_<effect> for every built-in; nullptr: everything on, quality 1.
    IVars* vars = nullptr;
};

// The last render() call, except targets / targetBytes (alive now).
struct PostFxStats_t {
    uint32_t passes = 0;  // full-screen draws and compute passes
    uint32_t effects = 0;  // effects that ran
    uint64_t pixelsShaded = 0;
    bool copied = false;  // nothing ran: the input was copied
    uint32_t targets = 0;  // intermediate targets in the pool, kept images included
    uint64_t targetBytes = 0;
};

class IPostFx {
public:
    virtual ~IPostFx() = default;

    // Calling it again starts over (every stack, volume and custom effect is forgotten). Loads the built-in shaders
    // (compiled in jobs; until they are ready render() copies) and defines the variables. false: a GPU resource
    // could not be made (see lastError()).
    virtual bool initialize(const PostFxDesc_t& desc) = 0;
    virtual void shutdown() = 0;  // frees every GPU resource
    // Main thread, once per frame after IShaders::pump(): turns ready bytecode into GPU shaders (hot reload too) and frees
    // the kept images of views that are gone.
    virtual void pump() = 0;
    // Every shader (built-in and custom) is ready. Until the built-ins are, render() copies; a custom effect whose
    // shader is not ready (or failed) is skipped.
    [[nodiscard]] virtual bool ready() const = 0;
    [[nodiscard]] virtual const char* lastError() const = 0;

    // --- stacks. Calls with a stale id, an unknown effect or parameter, or a wrong type do nothing and return false.
    [[nodiscard]] virtual PostStackId_t createStack() = 0;
    virtual void destroyStack(PostStackId_t stack) = 0;  // its volumes go with it
    virtual bool setEnabled(PostStackId_t stack, std::string_view effect, bool enabled) = 0;
    virtual bool setFloat(PostStackId_t stack, std::string_view effect, std::string_view name, float value) = 0;
    virtual bool setInt(PostStackId_t stack, std::string_view effect, std::string_view name, int value) = 0;
    virtual bool setVec(PostStackId_t stack, std::string_view effect, std::string_view name, const glm::vec4& value) = 0;
    virtual bool setColor(PostStackId_t stack, std::string_view effect, std::string_view name, const glm::vec4& value) = 0;
    // An invalid handle: the parameter's default (white 1x1).
    virtual bool setTexture(PostStackId_t stack, std::string_view effect, std::string_view name, GpuTextureHandle_t value) = 0;
    // The listed effects move to the front in the listed order; the others follow in their current order.
    // false (nothing changes): an unknown or repeated name.
    virtual bool setOrder(PostStackId_t stack, std::span<const std::string> effects) = 0;
    // Every effect of the stack in run order (enabled or not). Empty for a stale id.
    [[nodiscard]] virtual std::vector<std::string> order(PostStackId_t stack) const = 0;

    // --- custom effects. false, with the effect's name and the reason in lastError(): the name is taken, the placement
    // names no effect, too many parameters, pre-passes or textures in one pass, a default of the wrong type, a repeated name,
    // a pass that reads an image not drawn before it, a pass this device cannot run, or effects that read each other's
    // images in a circle.
    virtual bool registerEffect(const PostEffectDesc_t& desc) = 0;

    // --- volumes (belong to one stack)
    [[nodiscard]] virtual PostVolumeId_t createVolume(PostStackId_t stack, const PostVolumeDesc_t& desc) = 0;
    virtual bool setVolume(PostVolumeId_t volume, const PostVolumeDesc_t& desc) = 0;  // move / reshape
    virtual void destroyVolume(PostVolumeId_t volume) = 0;
    virtual bool overrideEnabled(PostVolumeId_t volume, std::string_view effect, bool enabled) = 0;
    // The value must hold the parameter's alternative (see PostValue_t).
    virtual bool overrideValue(PostVolumeId_t volume, std::string_view effect, std::string_view name, const PostValue_t& value) = 0;

    // Blends the stack's settings with its volumes at the position into the settings render() uses. render() calls
    // it itself with its camera position; call it directly to read the result below without rendering.
    virtual void resolve(PostStackId_t stack, const glm::vec3& position) = 0;
    // The result of the last resolve (or render) of the stack; nothing / false for unknown names or a stale id.
    [[nodiscard]] virtual bool enabled(PostStackId_t stack, std::string_view effect) const = 0;
    [[nodiscard]] virtual std::optional<PostValue_t> value(PostStackId_t stack, std::string_view effect, std::string_view name) const = 0;

    // --- frame. Records passes through IGraphics (outside any render pass). Intermediate targets are pooled and
    // follow the output's size (a target unused for a few renders is freed).
    virtual void render(const PostRenderDesc_t& desc) = 0;
    [[nodiscard]] virtual PostFxStats_t stats() const = 0;

    // The union of PostEffectDesc_t::needs over the effects that render() would run for a camera at this position (volumes
    // can turn effects on), with a depth image. Resolves the stack like render(). Nothing for a stale id.
    [[nodiscard]] virtual PostNeeds_t needs(PostStackId_t stack, const glm::vec3& position) = 0;

    // Runs the effects of the stage kLight, before the scene of this view is lit; IRenderer calls it when needs() says `light`.
    // `desc` as for render(), without input and output: `depth` and `surface` of the opaque scene. Returns the image
    // kPostLightOcclusion at the size of `depth`, or an invalid handle. It holds until render() of the same view, whose
    // effects can read it, or the next renderLight().
    [[nodiscard]] virtual GpuTextureHandle_t renderLight(const PostRenderDesc_t& desc) = 0;

    // Every shader of this effect is ready: enabled, it draws. ready() cannot tell which of many effects is broken, this can,
    // for a game that shows another effect instead. false for an unknown name.
    [[nodiscard]] virtual bool effectReady(std::string_view effect) const = 0;
};

inline constexpr char kPostFxInterface[] = "PostFx001";

}  // namespace zigzag
