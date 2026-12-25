#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_shaders.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

namespace zigzag {

// How an effect is drawn: one pass, or one of the built-in pass chains.
enum class EPostPasses : uint8_t { kSingle, kBloom, kDof };

// A GPU shader made from an IShaders id once its bytecode is ready.
struct PostShader_t {
    ShaderId_t id = 0;
    EShaderKind kind = EShaderKind::kFragment;
    GpuShaderHandle_t gpu;
    uint32_t version = 0;       // the IShaders version `gpu` was made from
    uint32_t samplerCount = 0;  // texture slots to bind
    std::string error;          // the last failure already reported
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
};

using PostParams_t = std::array<glm::vec4, kPostMaxParams + 1>;

// What every pass of one render() shares.
struct PostFrameInfo_t {
    GpuTextureHandle_t depth;
    glm::uvec2 inputSize{0};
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
    std::span<const PostImage_t> passImages;  // of the pre-passes that ran, postfx_passes.hlsli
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
    bool setValue(PostStackId_t stack, std::string_view effect, std::string_view name, const PostValue_t& value,
                  EPostParamType type);
    void fail(std::string message);

    // --- GPU side (post_render.cpp)
    bool createResources();
    void releaseResources();
    void loadShader(PostShader_t& shader, const std::string& file, const std::string& entry, EShaderKind kind);
    void refreshShader(PostShader_t& shader);
    [[nodiscard]] bool shaderReady(const PostShader_t& shader) const;
    [[nodiscard]] bool builtinsReady() const;
    [[nodiscard]] bool effectRuns(const PostSetting_t& setting, const PostFrameInfo_t& frame) const;
    [[nodiscard]] GpuPipelineHandle_t pipelineFor(GpuShaderHandle_t fragment, EGpuFormat format, EGpuBlend blend);
    void dropPipelines(GpuShaderHandle_t fragment);
    [[nodiscard]] PostImage_t acquire(uint32_t width, uint32_t height);
    void release(const PostImage_t& image);
    void trimTargets();
    [[nodiscard]] bool outputFor(const PostRenderDesc_t& desc, PostImage_t& output) const;
    void copy(const PostImage_t& input, const PostImage_t& output);
    void runEffect(const PostSetting_t& setting, const PostImage_t& source, const PostImage_t& target);
    void runPasses(const PostEffect_t& effect, PostPass_t last);
    void runBloom(const PostEffect_t& effect, const PostParams_t& params, const PostImage_t& source, const PostImage_t& target);
    void runDof(const PostEffect_t& effect, const PostParams_t& params, const PostImage_t& source, const PostImage_t& target);
    void draw(const PostPass_t& pass);
    void bindSun();
    void bindView();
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
    std::vector<PostPipeline_t> m_pipelines;
    std::vector<PostTarget_t> m_targets;
    uint64_t m_renderCount = 0;
    PostFrameInfo_t m_frame;  // of the render() in progress
    PostFxStats_t m_stats;
};

}  // namespace zigzag
