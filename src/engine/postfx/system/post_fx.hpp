#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_shaders.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

namespace zigzag {

inline constexpr uint32_t kPostSunAtlasSlot = 2 + kPostMaxTextures;
inline constexpr uint32_t kPostPassImageSlot = kPostSunAtlasSlot + 1;  // the pre-pass images, then the reads

// How an effect is drawn: one pass, or one of the built-in pass chains.
enum class EPostPasses : uint8_t { kSingle, kBloom, kDof };

// The uniform blocks a compute shader may have, found by name (postfx_compute.hlsli).
enum class EPostBlock : uint8_t { kFrame, kParams, kView, kOwn };

// A GPU shader made from an IShaders id once its bytecode is ready.
struct PostShader_t {
    ShaderId_t id = 0;
    EShaderKind kind = EShaderKind::kFragment;
    GpuShaderHandle_t gpu;
    uint32_t version = 0;       // the IShaders version `gpu` was made from
    uint32_t samplerCount = 0;  // texture slots to bind
    uint32_t blockBytes = 0;    // size of the uniform block at b1
    std::string error;          // the last failure already reported
    // Compute only, matched by name: registers have no gaps there, so a shader numbers just what it reads.
    std::vector<std::string> names;    // what it may read: index = texture slot of a fragment pass
    std::vector<uint32_t> slots;       // per register: the index into names
    std::vector<EPostBlock> blocks;    // per register
    std::array<uint32_t, 3> threads{};
    bool setup = false;  // PostPassDesc_t::setup fills the shader's own uniform block
    GpuComputePipelineHandle_t pipeline;
};

// An image an effect reads from another one.
struct PostRead_t {
    std::string image;
    float value = 1.0f;
    GpuTextureHandle_t fallback;  // 1x1, every channel `value`
    bool optional = false;        // no message when nobody registered a publisher
    bool reported = false;        // a publisher that is missing or runs too late is reported once
};

struct PostEffect_t {
    std::string name;
    std::string var;  // "postfx_<name>" for built-ins, "" for custom effects
    EPostPasses passes = EPostPasses::kSingle;
    std::string shaderFile;
    std::vector<std::string> entries;   // one per pass of the chain; a custom effect: its own, then its pre-passes
    std::vector<PostShader_t> shaders;  // the same order
    std::vector<PostParamDesc_t> params;
    std::vector<uint32_t> slots;  // per parameter: its postParams index, or its texture index for a texture
    uint32_t uniformCount = 0;    // non-texture parameters; postParams[uniformCount] is free for the passes
    bool requiresDepth = false;
    bool sunShadow = false;
    bool viewMatrices = false;
    std::vector<PostPassDesc_t> prePasses;
    std::vector<uint32_t> images;  // PostEffectDesc_t::images
    std::vector<PostRead_t> reads;
    bool imagesOnly = false;  // entries[0] and shaders[0] are unused
    std::vector<uint32_t> kept;  // the pre-passes with PostPassDesc_t::keep
    EPostNeed needs = EPostNeed::kNone;
    uint32_t jitterSamples = 0;
    EPostStage stage = EPostStage::kOutput;
    bool stageReported = false;  // that it runs too late is reported once
};

struct PostSetting_t {
    uint32_t effect = 0;  // index into CPostFx::m_effects
    bool enabled = false;
    std::vector<PostValue_t> values;  // per parameter
};

struct PostStack_t {
    uint32_t generation = 0;
    bool alive = false;
    std::vector<PostSetting_t> settings;  // in run order
    std::vector<PostSetting_t> resolved;  // settings + volumes, from the last resolve
};

struct PostOverride_t {
    uint32_t effect = 0;
    int32_t param = -1;  // -1: the enabled flag (value: int 0 / 1)
    PostValue_t value;
};

struct PostVolume_t {
    uint32_t generation = 0;
    bool alive = false;
    PostStackId_t stack;
    uint64_t serial = 0;  // creation order (ties of priority)
    PostVolumeDesc_t desc;
    std::vector<PostOverride_t> overrides;
};

struct PostTarget_t {
    GpuTextureHandle_t texture;
    uint32_t width = 0;
    uint32_t height = 0;
    EGpuFormat format = EGpuFormat::kUndefined;
    uint32_t depth = 1;    // > 1: 3D
    bool compute = false;  // written by compute shaders, not drawn into
    bool inUse = false;
    uint64_t lastUse = 0;  // render count
};

struct PostPipeline_t {
    GpuShaderHandle_t fragment;
    EGpuFormat format = EGpuFormat::kUndefined;
    EGpuBlend blend = EGpuBlend::kNone;
    GpuPipelineHandle_t pipeline;
};

// An image a pass reads or writes.
struct PostImage_t {
    GpuTextureHandle_t texture;
    uint32_t width = 0;
    uint32_t height = 0;
    EGpuFormat format = EGpuFormat::kUndefined;
    bool encode = false;  // writes into it are sRGB-encoded
    bool pooled = false;  // an intermediate target (released after use)
    uint32_t depth = 1;   // > 1: 3D
    bool unfiltered = false;  // its texels must not be mixed
};

// The image of a pass with PostPassDesc_t::keep, from one frame of a view to the next.
struct PostKept_t {
    PostStackId_t stack;
    uint32_t historyId = 0;
    uint32_t effect = 0;
    uint32_t pass = 0;
    PostImage_t image;
    uint64_t render = 0;  // render count when it was drawn
    uint64_t frame = 0;   // frame count when it was drawn
};

// An image kept for the effects that run later in this render().
struct PostPublished_t {
    std::string_view name;  // PostPassDesc_t::publish
    PostImage_t image;
};

using PostParams_t = std::array<glm::vec4, kPostMaxParams + 1>;

// b0 of postfx_common.hlsli and postfx_compute.hlsli.
struct FrameUniforms_t {
    glm::vec4 size{0.0f};
    glm::vec4 source{0.0f};
    glm::vec4 time{0.0f};
    glm::vec4 camera{0.0f};
};

// What every pass of one render() shares.
struct PostFrameInfo_t {
    GpuTextureHandle_t depth;
    glm::uvec2 inputSize{0};
    glm::uvec2 outputSize{0};
    bool hasDepth = false;
    float time = 0.0f;
    int quality = 1;
    PostCamera_t camera;
    const PostRenderDesc_t* desc = nullptr;  // the render() argument: sun, view, projection
};

struct PostPass_t {
    const PostShader_t* shader = nullptr;
    PostImage_t source;
    PostImage_t target;
    std::array<GpuTextureHandle_t, kPostMaxTextures> textures{};
    const PostParams_t* params = nullptr;
    EGpuBlend blend = EGpuBlend::kNone;
    EGpuLoadOp load = EGpuLoadOp::kDontCare;
    const char* name = "postfx";
    bool sunShadow = false;     // bind postfx_sun.hlsli's block and atlas
    bool viewMatrices = false;  // bind postfx_view.hlsli's block
    // t7 on: postfx_passes.hlsli, postfx_surface.hlsli, postfx_motion.hlsli, postfx_inputs.hlsli (reads, kept images)
    std::span<const PostImage_t> images;
    bool historyValid = false;            // of the kept images
    std::span<const std::byte> block;     // b1 in place of `params` (PostPassDesc_t::setup)
};

// Interface: IPostFx (PostFx001). The CPU side (effects, stacks, volumes) is in post_fx.cpp, the GPU side (shaders,
// pipelines, targets, passes) in post_render.cpp.
class CPostFx final : public IPostFx {
public:
    bool initialize(const PostFxDesc_t& desc) override;
    void shutdown() override;
    void pump() override;
    [[nodiscard]] bool ready() const override;
    [[nodiscard]] const char* lastError() const override { return m_error.c_str(); }

    [[nodiscard]] PostStackId_t createStack() override;
    void destroyStack(PostStackId_t stack) override;
    bool setEnabled(PostStackId_t stack, std::string_view effect, bool enabled) override;
    bool setFloat(PostStackId_t stack, std::string_view effect, std::string_view name, float value) override;
    bool setInt(PostStackId_t stack, std::string_view effect, std::string_view name, int value) override;
    bool setVec(PostStackId_t stack, std::string_view effect, std::string_view name, const glm::vec4& value) override;
    bool setColor(PostStackId_t stack, std::string_view effect, std::string_view name, const glm::vec4& value) override;
    bool setTexture(PostStackId_t stack, std::string_view effect, std::string_view name, GpuTextureHandle_t value) override;
    bool setOrder(PostStackId_t stack, std::span<const std::string> effects) override;
    [[nodiscard]] std::vector<std::string> order(PostStackId_t stack) const override;

    bool registerEffect(const PostEffectDesc_t& desc) override;

    [[nodiscard]] PostVolumeId_t createVolume(PostStackId_t stack, const PostVolumeDesc_t& desc) override;
    bool setVolume(PostVolumeId_t volume, const PostVolumeDesc_t& desc) override;
    void destroyVolume(PostVolumeId_t volume) override;
    bool overrideEnabled(PostVolumeId_t volume, std::string_view effect, bool enabled) override;
    bool overrideValue(PostVolumeId_t volume, std::string_view effect, std::string_view name, const PostValue_t& value) override;

    void resolve(PostStackId_t stack, const glm::vec3& position) override;
    [[nodiscard]] bool enabled(PostStackId_t stack, std::string_view effect) const override;
    [[nodiscard]] std::optional<PostValue_t> value(PostStackId_t stack, std::string_view effect, std::string_view name) const override;

    void render(const PostRenderDesc_t& desc) override;
    [[nodiscard]] PostFxStats_t stats() const override { return m_stats; }
    [[nodiscard]] PostNeeds_t needs(PostStackId_t stack, const glm::vec3& position) override;
    [[nodiscard]] GpuTextureHandle_t renderLight(const PostRenderDesc_t& desc) override;
    [[nodiscard]] bool effectReady(std::string_view effect) const override;

private:
    // --- CPU side (post_fx.cpp)
    void addBuiltinEffects();
    void addEffect(PostEffect_t effect, EPostPlace place, std::string_view relativeTo);
    void defineVars();
    [[nodiscard]] PostStack_t* findStack(PostStackId_t stack);
    [[nodiscard]] const PostStack_t* findStack(PostStackId_t stack) const;
    [[nodiscard]] PostVolume_t* findVolume(PostVolumeId_t volume);
    [[nodiscard]] int32_t findEffect(std::string_view name) const;
    [[nodiscard]] int32_t findParam(uint32_t effect, std::string_view name) const;
    [[nodiscard]] std::string passFault(const PostEffectDesc_t& desc) const;
    [[nodiscard]] std::string cycleFault(const PostEffectDesc_t& desc) const;
    bool setValue(PostStackId_t stack, std::string_view effect, std::string_view name, const PostValue_t& value,
                  EPostParamType type);
    void fail(std::string message);

    // --- GPU side (post_render.cpp)
    bool createResources();
    void releaseResources();
    void loadShader(PostShader_t& shader, const std::string& file, const std::string& entry, EShaderKind kind,
                    std::vector<ShaderDefine_t> defines = {});
    [[nodiscard]] bool createFallbacks(PostEffect_t& effect);
    [[nodiscard]] bool createSolids(const PostEffect_t& effect);
    void refreshShader(PostShader_t& shader);
    [[nodiscard]] std::string matchCompute(PostShader_t& shader, const ShaderReflection_t& reflection) const;
    [[nodiscard]] bool shaderReady(const PostShader_t& shader) const;
    [[nodiscard]] bool shadersReady(const PostEffect_t& effect) const;
    [[nodiscard]] bool builtinsReady() const;
    [[nodiscard]] bool effectRuns(const PostSetting_t& setting, bool hasDepth) const;
    // light: those of renderLight(), otherwise those of render().
    [[nodiscard]] std::vector<const PostSetting_t*> effectsToRun(const PostStack_t& stack, bool hasDepth, bool light);
    void beginRender();
    void releasePublished();
    [[nodiscard]] bool readBy(std::span<const PostSetting_t* const> effects, std::string_view image) const;
    void dropLateScene(std::vector<const PostSetting_t*>& active);
    void reportUnserved(std::span<const PostSetting_t* const> active);
    void dropUnread(std::vector<const PostSetting_t*>& active) const;
    [[nodiscard]] GpuPipelineHandle_t pipelineFor(GpuShaderHandle_t fragment, EGpuFormat format, EGpuBlend blend);
    void dropPipelines(GpuShaderHandle_t fragment);
    [[nodiscard]] PostImage_t acquire(uint32_t width, uint32_t height, EGpuFormat format = EGpuFormat::kRgba16Float, bool compute = false,
                                      uint32_t depth = 1);
    void release(const PostImage_t& image);
    void discard(const PostImage_t& image);
    void trimTargets();
    void countTargets();
    [[nodiscard]] PostKept_t* findKept(uint32_t effect, uint32_t pass);
    [[nodiscard]] std::vector<PostImage_t> keptImages(uint32_t effect, std::span<const glm::uvec2> sizes, bool& valid);
    void keep(uint32_t effect, uint32_t pass, const PostImage_t& image);
    void dropKept(const std::function<bool(const PostKept_t&)>& condition);
    [[nodiscard]] bool outputFor(const PostRenderDesc_t& desc, PostImage_t& output) const;
    void copy(const PostImage_t& input, const PostImage_t& output);
    void runEffect(const PostSetting_t& setting, std::span<const PostSetting_t* const> later, const PostImage_t& source,
                   const PostImage_t& target);
    void runPasses(uint32_t index, std::span<const PostSetting_t* const> later, PostPass_t last);
    [[nodiscard]] std::vector<PostImage_t> readImages(const PostEffect_t& effect) const;
    // An image of the renderer with one texel per pixel of the scene, or `missing` (1x1) when the render() has none.
    [[nodiscard]] PostImage_t sceneImage(GpuTextureHandle_t image, GpuTextureHandle_t missing) const;
    void publish(std::string_view name, const PostImage_t& image);
    [[nodiscard]] uint32_t setupPass(const PostEffect_t& effect, const PostPassDesc_t& desc, const PostPass_t& pass,
                                     glm::uvec2 size, std::span<std::byte> block);
    void runBloom(const PostEffect_t& effect, const PostParams_t& params, const PostImage_t& source, const PostImage_t& target);
    void runDof(const PostEffect_t& effect, const PostParams_t& params, const PostImage_t& source, const PostImage_t& target);
    void draw(const PostPass_t& pass);
    void dispatch(const PostPass_t& pass);
    [[nodiscard]] FrameUniforms_t frameUniforms(const PostPass_t& pass) const;
    void bindImage(const PostPass_t& pass, EShaderStage stage, uint32_t slot, uint32_t image);
    void bindSun();
    void bindView(EShaderStage stage, uint32_t slot);
    [[nodiscard]] PostParams_t packParams(const PostEffect_t& effect, const PostSetting_t& setting,
                                          std::array<GpuTextureHandle_t, kPostMaxTextures>& textures) const;
    [[nodiscard]] bool varOn(const std::string& name) const;
    [[nodiscard]] int quality() const;

    IGraphics* m_graphics = nullptr;
    IShaders* m_shaders = nullptr;
    IVars* m_vars = nullptr;
    std::string m_error;

    std::vector<PostEffect_t> m_effects;
    std::vector<uint32_t> m_defaultOrder;  // effect indices, the order of a new stack
    std::vector<PostStack_t> m_stacks;
    std::vector<PostVolume_t> m_volumes;
    uint64_t m_volumeSerial = 0;

    PostShader_t m_vertex;
    PostShader_t m_copy;
    GpuSamplerHandle_t m_linearSampler;
    GpuSamplerHandle_t m_pointSampler;
    GpuTextureHandle_t m_white;
    // Made with the first effect that can need them: 0 for a kept image that is not there, and both as 3D images.
    GpuTextureHandle_t m_zero;
    GpuTextureHandle_t m_whiteVolume;
    GpuTextureHandle_t m_zeroVolume;
    GpuTextureHandle_t m_noSurface;  // for a render() without PostRenderDesc_t::surface
    std::vector<PostPipeline_t> m_pipelines;
    std::vector<PostTarget_t> m_targets;
    std::vector<PostPublished_t> m_published;  // of the renderLight() and render() in progress
    std::vector<PostKept_t> m_kept;
    uint64_t m_renderCount = 0;  // a renderLight() counts together with the render() after it
    bool m_lightRan = false;     // renderLight() ran, its render() did not yet
    uint64_t m_frameCount = 0;  // pump() calls
    PostFrameInfo_t m_frame;  // of the render() in progress
    PostFxStats_t m_stats;
};

}  // namespace zigzag
