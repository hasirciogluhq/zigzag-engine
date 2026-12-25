#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/postfx/system/post_fx.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <span>
#include <utility>

#include <glm/matrix.hpp>

namespace zigzag {

namespace {

constexpr EGpuFormat kIntermediateFormat = EGpuFormat::kRgba16Float;
constexpr uint64_t kTargetIdleRenders = 8;  // a pooled target unused for this many render() calls is freed

// b0 space3 of postfx_common.hlsli.
struct FrameUniforms_t {
    glm::vec4 size{0.0f};
    glm::vec4 source{0.0f};
    glm::vec4 time{0.0f};
    glm::vec4 camera{0.0f};
};

constexpr uint32_t kSunUniformSlot = 2;
constexpr uint32_t kSunAtlasSlot = 2 + kPostMaxTextures;
constexpr uint32_t kViewUniformSlot = 3;
constexpr uint32_t kPassImageSlot = kSunAtlasSlot + 1;

// b2 space3 of postfx_sun.hlsli.
struct SunUniforms_t {
    glm::mat4 inverseViewProjection{1.0f};
    glm::mat4 view{1.0f};
    std::array<glm::mat4, kSunMaxCascades> matrices{};
    std::array<glm::vec4, kSunMaxCascades> rects{};
    glm::vec4 splits{0.0f};
    glm::vec4 bias{0.0f};
    glm::vec4 direction{0.0f};
    glm::vec4 color{0.0f};
};

// b3 space3 of postfx_view.hlsli.
struct ViewUniforms_t {
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    glm::mat4 inverseView{1.0f};
    glm::mat4 inverseProjection{1.0f};
};

uint32_t passExtent(uint32_t fixed, uint32_t input, const PostPassDesc_t& pass) {
    if (fixed > 0) {
        return fixed;
    }
    const uint32_t full = pass.powerOfTwo ? std::bit_ceil(input) : input;
    return std::max(pass.halvings < 32 ? full >> pass.halvings : 0u, 1u);
}

glm::vec4 sizeVector(const PostImage_t& image) {
    const float width = static_cast<float>(std::max(image.width, 1u));
    const float height = static_cast<float>(std::max(image.height, 1u));
    return {width, height, 1.0f / width, 1.0f / height};
}

glm::vec4 toVec4(const PostValue_t& value) {
    if (const float* f = std::get_if<float>(&value)) {
        return {*f, 0.0f, 0.0f, 0.0f};
    }
    if (const int* i = std::get_if<int>(&value)) {
        return {static_cast<float>(*i), 0.0f, 0.0f, 0.0f};
    }
    if (const glm::vec4* v = std::get_if<glm::vec4>(&value)) {
        return *v;
    }
    return glm::vec4{0.0f};
}

// postfx_quality 0..2.
float bloomLevels(int quality) {
    return std::array{3.0f, 5.0f, 7.0f}[quality];
}

float fxaaSteps(int quality) {
    return std::array{4.0f, 8.0f, 12.0f}[quality];
}

float dofTaps(int quality) {
    return std::array{8.0f, 16.0f, 24.0f}[quality];
}

// The swapchain needs the encoding in the shader unless its format does it or holds linear HDR values.
bool swapchainNeedsEncode(EGpuFormat format) {
    return !isSrgbFormat(format) && format != EGpuFormat::kRgba16Float && format != EGpuFormat::kRgba32Float;
}

}  // namespace

// --- resources --------------------------------------------------------------

bool CPostFx::createResources() {
    m_linearSampler = m_graphics->createSampler({.debugName = "postfx linear"});
    m_pointSampler = m_graphics->createSampler({.minFilter = EGpuFilter::kNearest,
                                                .magFilter = EGpuFilter::kNearest,
                                                .mipFilter = EGpuFilter::kNearest,
                                                .debugName = "postfx point"});
    const std::array<uint8_t, 4> white{255, 255, 255, 255};
    m_white = m_graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm, .debugName = "postfx white"},
                                        std::as_bytes(std::span{white}));
    if (!m_linearSampler.valid() || !m_pointSampler.valid() || !m_white.valid()) {
        fail(std::string{"initialize: GPU resources failed: "} + m_graphics->lastError());
        return false;
    }
    return true;
}

void CPostFx::releaseResources() {
    if (m_graphics != nullptr) {
        for (const PostPipeline_t& pipeline : m_pipelines) {
            m_graphics->destroy(pipeline.pipeline);
        }
        for (const PostTarget_t& target : m_targets) {
            m_graphics->destroy(target.texture);
        }
        for (const PostEffect_t& effect : m_effects) {
            for (const PostShader_t& shader : effect.shaders) {
                m_graphics->destroy(shader.gpu);
            }
        }
        m_graphics->destroy(m_vertex.gpu);
        m_graphics->destroy(m_copy.gpu);
        m_graphics->destroy(m_linearSampler);
        m_graphics->destroy(m_pointSampler);
        m_graphics->destroy(m_white);
    }
    for (PostEffect_t& effect : m_effects) {
        for (PostShader_t& shader : effect.shaders) {
            shader.gpu = {};
            shader.version = 0;
        }
    }
    m_vertex.gpu = {};
    m_copy.gpu = {};
    m_linearSampler = {};
    m_pointSampler = {};
    m_white = {};
    m_pipelines.clear();
    m_targets.clear();
}

// --- shaders ----------------------------------------------------------------

void CPostFx::loadShader(PostShader_t& shader, const std::string& file, const std::string& entry, EShaderKind kind) {
    shader = {};
    shader.kind = kind;
    if (m_shaders != nullptr) {
        shader.id = m_shaders->load(file, {.kind = kind, .entry = entry});
    }
}

void CPostFx::refreshShader(PostShader_t& shader) {
    if (m_graphics == nullptr || m_shaders == nullptr || shader.id == 0) {
        return;
    }
    const ShaderState_t state = m_shaders->state(shader.id);
    if (!state.error.empty() && state.error != shader.error) {
        shader.error = state.error;
        fail("shader: " + state.error);
    }
    if (state.state != EShaderState::kReady || state.version == shader.version) {
        return;
    }
    shader.version = state.version;  // tried once per version, even if the GPU refuses it

    const EShaderStage stage = shader.kind == EShaderKind::kVertex ? EShaderStage::kVertex : EShaderStage::kFragment;
    std::string error;
    const GpuShaderHandle_t created = makeGpuShader(*m_graphics, *m_shaders, shader.id, stage, "postfx", error);
    if (!created.valid()) {
        fail("shader: " + error);
        return;
    }
    const GpuShaderHandle_t old = std::exchange(shader.gpu, created);
    shader.samplerCount = m_shaders->reflection(shader.id)->samplerCount();
    if (shader.kind == EShaderKind::kVertex) {
        for (const PostPipeline_t& pipeline : m_pipelines) {
            m_graphics->destroy(pipeline.pipeline);
        }
        m_pipelines.clear();
    } else if (old.valid()) {
        dropPipelines(old);
    }
    m_graphics->destroy(old);
}

void CPostFx::pump() {
    refreshShader(m_vertex);
    refreshShader(m_copy);
    for (PostEffect_t& effect : m_effects) {
        for (PostShader_t& shader : effect.shaders) {
            refreshShader(shader);
        }
    }
}

bool CPostFx::shaderReady(const PostShader_t& shader) const {
    return shader.gpu.valid();
}

bool CPostFx::builtinsReady() const {
    if (!shaderReady(m_vertex) || !shaderReady(m_copy)) {
        return false;
    }
    return std::ranges::all_of(m_effects, [this](const PostEffect_t& effect) {
        return effect.var.empty() || std::ranges::all_of(effect.shaders, [this](const PostShader_t& s) { return shaderReady(s); });
    });
}

bool CPostFx::ready() const {
    if (!builtinsReady()) {
        return false;
    }
    return std::ranges::all_of(m_effects, [this](const PostEffect_t& effect) {
        return std::ranges::all_of(effect.shaders, [this](const PostShader_t& s) { return shaderReady(s); });
    });
}

// --- pipelines and targets --------------------------------------------------

GpuPipelineHandle_t CPostFx::pipelineFor(GpuShaderHandle_t fragment, EGpuFormat format, EGpuBlend blend) {
    for (const PostPipeline_t& pipeline : m_pipelines) {
        if (pipeline.fragment == fragment && pipeline.format == format && pipeline.blend == blend) {
            return pipeline.pipeline;
        }
    }
    GpuPipelineDesc_t desc{.vertexShader = m_vertex.gpu, .fragmentShader = fragment, .colorTargetCount = 1, .debugName = "postfx"};
    desc.colorTargets[0] = {.format = format, .blend = blend};
    const GpuPipelineHandle_t pipeline = m_graphics->createPipeline(desc);
    if (!pipeline.valid()) {
        fail(std::string{"createPipeline failed: "} + m_graphics->lastError());
    }
    m_pipelines.push_back({.fragment = fragment, .format = format, .blend = blend, .pipeline = pipeline});  // failures too: no retry per frame
    return pipeline;
}

void CPostFx::dropPipelines(GpuShaderHandle_t fragment) {
    std::erase_if(m_pipelines, [&](const PostPipeline_t& pipeline) {
        if (pipeline.fragment != fragment) {
            return false;
        }
        m_graphics->destroy(pipeline.pipeline);
        return true;
    });
}

PostImage_t CPostFx::acquire(uint32_t width, uint32_t height) {
    PostImage_t image{.width = width, .height = height, .format = kIntermediateFormat, .pooled = true};
    for (PostTarget_t& target : m_targets) {
        if (!target.inUse && target.width == width && target.height == height) {
            target.inUse = true;
            target.lastUse = m_renderCount;
            image.texture = target.texture;
            return image;
        }
    }
    image.texture = m_graphics->createTexture({.width = width,
                                               .height = height,
                                               .format = kIntermediateFormat,
                                               .usage = EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled,
                                               .debugName = "postfx target"},
                                              {});
    if (!image.texture.valid()) {
        fail(std::string{"target creation failed: "} + m_graphics->lastError());
        return image;
    }
    m_targets.push_back({.texture = image.texture, .width = width, .height = height, .inUse = true, .lastUse = m_renderCount});
    return image;
}

void CPostFx::release(const PostImage_t& image) {
    if (!image.pooled) {
        return;
    }
    for (PostTarget_t& target : m_targets) {
        if (target.texture == image.texture) {
            target.inUse = false;
        }
    }
}

void CPostFx::trimTargets() {
    std::erase_if(m_targets, [&](const PostTarget_t& target) {
        if (target.inUse || m_renderCount - target.lastUse < kTargetIdleRenders) {
            return false;
        }
        m_graphics->destroy(target.texture);
        return true;
    });
    m_stats.targets = static_cast<uint32_t>(m_targets.size());
    m_stats.targetBytes = 0;
    for (const PostTarget_t& target : m_targets) {
        m_stats.targetBytes += uint64_t{target.width} * target.height * bytesPerPixel(kIntermediateFormat);
    }
}

// --- render -----------------------------------------------------------------

bool CPostFx::varOn(const std::string& name) const {
    return m_vars == nullptr || name.empty() || m_vars->getBool(name);
}

int CPostFx::quality() const {
    return m_vars != nullptr ? std::clamp(m_vars->getInt("postfx_quality"), 0, 2) : 1;
}

bool CPostFx::outputFor(const PostRenderDesc_t& desc, PostImage_t& output) const {
    if (desc.output.valid()) {
        const GpuTextureInfo_t info = m_graphics->textureInfo(desc.output);
        output = {.texture = desc.output, .width = info.width, .height = info.height, .format = info.format, .encode = desc.encodeSrgb};
        return info.width > 0;
    }
    const std::optional<GpuFrame_t> frame = m_graphics->currentFrame();
    if (!frame) {
        return false;
    }
    output = {.texture = frame->target, .width = frame->width, .height = frame->height, .format = frame->format,
              .encode = swapchainNeedsEncode(frame->format)};
    return true;
}

bool CPostFx::effectRuns(const PostSetting_t& setting, const PostFrameInfo_t& frame) const {
    const PostEffect_t& effect = m_effects[setting.effect];
    if (!setting.enabled || !varOn(effect.var) || (effect.requiresDepth && !frame.hasDepth)) {
        return false;
    }
    return std::ranges::all_of(effect.shaders, [this](const PostShader_t& s) { return shaderReady(s); });
}

void CPostFx::render(const PostRenderDesc_t& desc) {
    m_stats.passes = 0;
    m_stats.effects = 0;
    m_stats.pixelsShaded = 0;
    m_stats.copied = false;
    if (m_graphics == nullptr) {
        return;
    }
    PostImage_t output;
    if (!outputFor(desc, output)) {
        return;
    }
    const GpuTextureInfo_t inputInfo = m_graphics->textureInfo(desc.input);
    if (inputInfo.width == 0) {
        fail("render: the input is not a texture");
        return;
    }
    const PostImage_t input{.texture = desc.input, .width = inputInfo.width, .height = inputInfo.height, .format = inputInfo.format};
    ++m_renderCount;
    m_frame = {.depth = desc.depth,
               .inputSize = {inputInfo.width, inputInfo.height},
               .hasDepth = desc.depth.valid() && m_graphics->textureInfo(desc.depth).width > 0,
               .time = desc.time,
               .quality = quality(),
               .camera = desc.camera,
               .desc = &desc};

    std::vector<const PostSetting_t*> active;
    if (const PostStack_t* stack = findStack(desc.stack)) {
        resolve(desc.stack, desc.camera.position);
        if (builtinsReady() && varOn("postfx_enable")) {
            for (const PostSetting_t& setting : stack->resolved) {
                if (effectRuns(setting, m_frame)) {
                    active.push_back(&setting);
                }
            }
        }
    }

    m_graphics->pushDebugGroup("postfx");
    if (active.empty()) {
        copy(input, output);
        m_stats.copied = true;
    }
    PostImage_t source = input;
    for (std::size_t i = 0; i < active.size(); ++i) {
        const PostImage_t target = i + 1 == active.size() ? output : acquire(output.width, output.height);
        if (!target.texture.valid()) {
            copy(source, output);
            release(source);
            break;
        }
        runEffect(*active[i], source, target);
        ++m_stats.effects;
        release(source);
        source = target;
    }
    m_graphics->popDebugGroup();
    m_frame.desc = nullptr;
    trimTargets();
}

void CPostFx::copy(const PostImage_t& input, const PostImage_t& output) {
    if (output.encode && shaderReady(m_vertex) && shaderReady(m_copy)) {
        const PostParams_t params{};
        draw({.shader = &m_copy, .source = input, .target = output, .params = &params, .name = "postfx copy"});
        return;
    }
    const GpuTextureRegion_t from{.texture = input.texture};
    const GpuTextureRegion_t to{.texture = output.texture};
    const bool sameSize = input.width == output.width && input.height == output.height;
    if (sameSize && input.format == output.format) {
        m_graphics->copyTexture(from, to);
    } else {
        m_graphics->blitTexture(from, to, sameSize ? EGpuFilter::kNearest : EGpuFilter::kLinear);
    }
}

PostParams_t CPostFx::packParams(const PostEffect_t& effect, const PostSetting_t& setting,
                                 std::array<GpuTextureHandle_t, kPostMaxTextures>& textures) const {
    PostParams_t params{};
    for (std::size_t i = 0; i < effect.params.size(); ++i) {
        const uint32_t slot = effect.slots[i];
        if (effect.params[i].type == EPostParamType::kTexture) {
            textures[slot] = std::get<GpuTextureHandle_t>(setting.values[i]);
        } else {
            params[slot] = toVec4(setting.values[i]);
        }
    }
    return params;
}

void CPostFx::runEffect(const PostSetting_t& setting, const PostImage_t& source, const PostImage_t& target) {
    const PostEffect_t& effect = m_effects[setting.effect];
    std::array<GpuTextureHandle_t, kPostMaxTextures> textures{};
    PostParams_t params = packParams(effect, setting, textures);
    switch (effect.passes) {
        case EPostPasses::kBloom: runBloom(effect, params, source, target); return;
        case EPostPasses::kDof: runDof(effect, params, source, target); return;
        case EPostPasses::kSingle: break;
    }
    if (effect.name == kPostFxaa) {
        params[effect.uniformCount].x = fxaaSteps(m_frame.quality);
    }
    runPasses(effect, {.shader = &effect.shaders[0], .source = source, .target = target, .textures = textures, .params = &params,
                       .name = effect.name.c_str(), .sunShadow = effect.sunShadow, .viewMatrices = effect.viewMatrices});
}

// The effect's pre-passes, each into its own image, then its own pass `last` with all of them bound.
void CPostFx::runPasses(const PostEffect_t& effect, PostPass_t last) {
    std::vector<PostImage_t> images;
    for (std::size_t i = 0; i < effect.prePasses.size(); ++i) {
        const PostPassDesc_t& desc = effect.prePasses[i];
        const PostImage_t image = acquire(passExtent(desc.width, m_frame.inputSize.x, desc),
                                          passExtent(desc.height, m_frame.inputSize.y, desc));
        if (!image.texture.valid()) {
            break;
        }
        PostPass_t pass = last;
        pass.shader = &effect.shaders[i + 1];
        pass.target = image;
        pass.passImages = images;
        draw(pass);
        images.push_back(image);
    }
    if (images.size() == effect.prePasses.size()) {
        last.passImages = images;
        draw(last);
    } else {
        copy(last.source, last.target);
    }
    for (const PostImage_t& image : images) {
        release(image);
    }
}

void CPostFx::runBloom(const PostEffect_t& effect, const PostParams_t& params, const PostImage_t& source, const PostImage_t& target) {
    std::vector<PostImage_t> levels;
    uint32_t width = target.width / 2;
    uint32_t height = target.height / 2;
    const auto wanted = static_cast<std::size_t>(bloomLevels(m_frame.quality));
    while (levels.size() < wanted && width >= 2 && height >= 2) {
        const PostImage_t level = acquire(width, height);
        if (!level.texture.valid()) {
            break;
        }
        levels.push_back(level);
        width /= 2;
        height /= 2;
    }
    if (levels.empty()) {
        copy(source, target);  // too small to bloom
        return;
    }

    PostParams_t chain = params;
    chain[effect.uniformCount].x = static_cast<float>(levels.size());
    draw({.shader = &effect.shaders[0], .source = source, .target = levels[0], .params = &chain, .name = "bloom prefilter"});
    for (std::size_t i = 1; i < levels.size(); ++i) {
        draw({.shader = &effect.shaders[1], .source = levels[i - 1], .target = levels[i], .params = &chain, .name = "bloom down"});
    }
    for (std::size_t i = levels.size() - 1; i > 0; --i) {
        draw({.shader = &effect.shaders[2], .source = levels[i], .target = levels[i - 1], .params = &chain,
              .blend = EGpuBlend::kAdditive, .load = EGpuLoadOp::kLoad, .name = "bloom up"});
    }
    PostPass_t composite{.shader = &effect.shaders[3], .source = source, .target = target, .params = &chain, .name = "bloom composite"};
    composite.textures[0] = levels[0].texture;
    draw(composite);
    for (const PostImage_t& level : levels) {
        release(level);
    }
}

void CPostFx::runDof(const PostEffect_t& effect, const PostParams_t& params, const PostImage_t& source, const PostImage_t& target) {
    const uint32_t width = std::max(target.width / 2, 1u);
    const uint32_t height = std::max(target.height / 2, 1u);
    const PostImage_t half = acquire(width, height);
    const PostImage_t blurred = acquire(width, height);
    if (!half.texture.valid() || !blurred.texture.valid()) {
        release(half);
        release(blurred);
        copy(source, target);
        return;
    }
    PostParams_t chain = params;
    chain[effect.uniformCount].x = dofTaps(m_frame.quality);
    draw({.shader = &effect.shaders[0], .source = source, .target = half, .params = &chain, .name = "dof prefilter"});
    draw({.shader = &effect.shaders[1], .source = half, .target = blurred, .params = &chain, .name = "dof blur"});
    PostPass_t composite{.shader = &effect.shaders[2], .source = source, .target = target, .params = &chain, .name = "dof composite"};
    composite.textures[0] = blurred.texture;
    draw(composite);
    release(half);
    release(blurred);
}

void CPostFx::bindSun() {
    const PostRenderDesc_t& desc = *m_frame.desc;
    const SunShadow_t& sun = desc.sun;
    const bool shadowed = sun.present && sun.cascadeCount > 0 && m_graphics->textureInfo(sun.atlas).width > 0;
    const SunUniforms_t uniforms{
        .inverseViewProjection = glm::inverse(desc.projection * desc.view),
        .view = desc.view,
        .matrices = sun.matrices,
        .rects = sun.rects,
        .splits = sun.splits,
        .bias = sun.depthBias,
        .direction = glm::vec4{sun.direction, shadowed ? static_cast<float>(sun.cascadeCount) : 0.0f},
        .color = glm::vec4{sun.present ? sun.color : glm::vec3{0.0f}, 1.0f / static_cast<float>(std::max(sun.atlasSize, 1u))},
    };
    m_graphics->setUniforms(EShaderStage::kFragment, kSunUniformSlot, uniforms);
    m_graphics->bindTexture(EShaderStage::kFragment, kSunAtlasSlot, shadowed ? sun.atlas : m_white, m_pointSampler);
}

void CPostFx::bindView() {
    const PostRenderDesc_t& desc = *m_frame.desc;
    const ViewUniforms_t uniforms{.view = desc.view,
                                  .projection = desc.projection,
                                  .inverseView = glm::inverse(desc.view),
                                  .inverseProjection = glm::inverse(desc.projection)};
    m_graphics->setUniforms(EShaderStage::kFragment, kViewUniformSlot, uniforms);
}

void CPostFx::draw(const PostPass_t& pass) {
    const GpuPipelineHandle_t pipeline = pipelineFor(pass.shader->gpu, pass.target.format, pass.blend);
    if (!pipeline.valid()) {
        return;
    }
    GpuRenderPassDesc_t desc{.colorCount = 1, .debugName = pass.name};
    desc.colors[0] = {.texture = pass.target.texture, .load = pass.load, .store = EGpuStoreOp::kStore};
    m_graphics->beginRenderPass(desc);
    m_graphics->bindPipeline(pipeline);

    const FrameUniforms_t frame{
        .size = sizeVector(pass.target),
        .source = sizeVector(pass.source),
        .time = {m_frame.time, static_cast<float>(m_frame.quality), m_frame.hasDepth ? 1.0f : 0.0f, pass.target.encode ? 1.0f : 0.0f},
        .camera = {m_frame.camera.nearPlane, m_frame.camera.farPlane, m_frame.camera.orthographic ? 1.0f : 0.0f, 0.0f},
    };
    m_graphics->setUniforms(EShaderStage::kFragment, 0, frame);
    m_graphics->setUniforms(EShaderStage::kFragment, 1, *pass.params);

    for (uint32_t slot = 0; slot < pass.shader->samplerCount; ++slot) {
        if (slot == 0) {
            m_graphics->bindTexture(EShaderStage::kFragment, 0, pass.source.texture, m_linearSampler);
        } else if (slot == 1) {
            m_graphics->bindTexture(EShaderStage::kFragment, 1, m_frame.hasDepth ? m_frame.depth : m_white, m_pointSampler);
        } else {
            const uint32_t index = slot - 2;
            GpuTextureHandle_t texture = index < kPostMaxTextures ? pass.textures[index] : GpuTextureHandle_t{};
            if (slot >= kPassImageSlot && slot - kPassImageSlot < pass.passImages.size()) {
                texture = pass.passImages[slot - kPassImageSlot].texture;
            }
            if (!texture.valid() || m_graphics->textureInfo(texture).width == 0) {
                texture = m_white;
            }
            m_graphics->bindTexture(EShaderStage::kFragment, slot, texture, m_linearSampler);
        }
    }
    if (pass.sunShadow) {
        bindSun();
    }
    if (pass.viewMatrices) {
        bindView();
    }
    m_graphics->draw(3, 1, 0);
    m_graphics->endRenderPass();
    ++m_stats.passes;
    m_stats.pixelsShaded += uint64_t{pass.target.width} * pass.target.height;
}

}  // namespace zigzag
