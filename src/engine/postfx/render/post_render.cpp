#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/postfx/system/post_fx.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <span>
#include <utility>

#include <glm/gtc/packing.hpp>
#include <glm/matrix.hpp>

namespace zigzag {

namespace {

constexpr EGpuFormat kIntermediateFormat = EGpuFormat::kRgba16Float;
constexpr uint64_t kTargetIdleRenders = 8;  // a pooled target unused for this many render() calls is freed
constexpr uint64_t kKeptIdleFrames = 3;     // kept images of a view that was not drawn for longer are freed

constexpr uint32_t kSunUniformSlot = 2;
constexpr uint32_t kViewUniformSlot = 3;

// Not every device can filter these.
bool isFloat32Format(EGpuFormat format) {
    return format == EGpuFormat::kR32Float || format == EGpuFormat::kRgba32Float;
}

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
    glm::mat4 previousView{1.0f};
    glm::mat4 previousProjection{1.0f};
    glm::vec4 jitter{0.0f};
};

// The uniform blocks of a compute shader by their HLSL names; any other is the pass's own.
EPostBlock blockOf(std::string_view name) {
    if (name == "PostFrame_t") {
        return EPostBlock::kFrame;
    }
    if (name == "PostParams_t") {
        return EPostBlock::kParams;
    }
    return name == "PostView_t" ? EPostBlock::kView : EPostBlock::kOwn;
}

EShaderStage stageOf(EShaderKind kind) {
    switch (kind) {
        case EShaderKind::kVertex: return EShaderStage::kVertex;
        case EShaderKind::kFragment: return EShaderStage::kFragment;
        case EShaderKind::kCompute: return EShaderStage::kCompute;
    }
    return EShaderStage::kFragment;
}

// sideHalvings: of this side alone, on top of those of the pass.
uint32_t passExtent(uint32_t fixed, uint32_t input, const PostPassDesc_t& pass, uint32_t sideHalvings) {
    if (fixed > 0) {
        return fixed;
    }
    const uint32_t full = pass.powerOfTwo ? std::bit_ceil(input) : input;
    const uint64_t halvings = uint64_t{pass.halvings} + sideHalvings;
    return std::max(halvings < 32 ? full >> halvings : 0u, 1u);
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

// The 1x1 images an effect sees in place of the images nobody published.
bool CPostFx::createFallbacks(PostEffect_t& effect) {
    for (PostRead_t& read : effect.reads) {
        if (m_graphics == nullptr) {
            continue;
        }
        const uint64_t pixel = glm::packHalf4x16(glm::vec4{read.value});
        read.fallback = m_graphics->createTexture(
            {.width = 1, .height = 1, .format = EGpuFormat::kRgba16Float, .debugName = "postfx fallback"}, std::as_bytes(std::span{&pixel, 1}));
        if (!read.fallback.valid()) {
            fail("registerEffect '" + effect.name + "': the fallback of '" + read.image + "' failed: " + m_graphics->lastError());
            for (const PostRead_t& made : effect.reads) {
                m_graphics->destroy(made.fallback);
            }
            return false;
        }
    }
    return true;
}

// The 1x1 images that stand for images which are not there: made once, by the first effect that has such images.
bool CPostFx::createSolids(const PostEffect_t& effect) {
    const auto make = [&](GpuTextureHandle_t& solid, uint8_t value, bool volume) {
        if (m_graphics == nullptr || solid.valid()) {
            return true;
        }
        const std::array<uint8_t, 4> pixel{value, value, value, value};
        solid = m_graphics->createTexture({.width = 1,
                                           .height = 1,
                                           .format = EGpuFormat::kRgba8Unorm,
                                           .debugName = "postfx solid",
                                           .type = volume ? EGpuTextureType::k3d : EGpuTextureType::kAuto},
                                          std::as_bytes(std::span{pixel}));
        if (!solid.valid()) {
            fail("registerEffect '" + effect.name + "': a 1x1 image failed: " + m_graphics->lastError());
        }
        return solid.valid();
    };
    if (hasFlag(effect.needs, EPostNeed::kSurface) && m_graphics != nullptr && !m_noSurface.valid()) {
        const uint64_t pixel = glm::packHalf4x16(glm::vec4{0.0f, 0.0f, 1.0f, -1.0f});  // decodeSurface(): not drawn
        m_noSurface = m_graphics->createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba16Float, .debugName = "postfx no surface"},
                                                std::as_bytes(std::span{&pixel, 1}));
        if (!m_noSurface.valid()) {
            fail("registerEffect '" + effect.name + "': a 1x1 image failed: " + m_graphics->lastError());
            return false;
        }
    }
    if (hasFlag(effect.needs, EPostNeed::kMotion) && !make(m_zero, 0, false)) {
        return false;
    }
    return std::ranges::all_of(effect.prePasses, [&](const PostPassDesc_t& pass) {
        const bool volume = pass.depth > 1;
        return (!volume || make(m_whiteVolume, 255, true)) && (!pass.keep || make(volume ? m_zeroVolume : m_zero, 0, volume));
    });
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
                m_graphics->destroy(shader.pipeline);
            }
            for (const PostRead_t& read : effect.reads) {
                m_graphics->destroy(read.fallback);
            }
        }
        m_graphics->destroy(m_vertex.gpu);
        m_graphics->destroy(m_copy.gpu);
        m_graphics->destroy(m_linearSampler);
        m_graphics->destroy(m_pointSampler);
        m_graphics->destroy(m_white);
        m_graphics->destroy(m_zero);
        m_graphics->destroy(m_whiteVolume);
        m_graphics->destroy(m_zeroVolume);
        m_graphics->destroy(m_noSurface);
    }
    for (PostEffect_t& effect : m_effects) {
        for (PostShader_t& shader : effect.shaders) {
            shader.gpu = {};
            shader.pipeline = {};
            shader.version = 0;
        }
    }
    m_vertex.gpu = {};
    m_copy.gpu = {};
    m_linearSampler = {};
    m_pointSampler = {};
    m_white = {};
    m_zero = {};
    m_whiteVolume = {};
    m_zeroVolume = {};
    m_noSurface = {};
    m_pipelines.clear();
    m_targets.clear();
    m_kept.clear();
    m_published.clear();
    m_lightRan = false;
}

// --- shaders ----------------------------------------------------------------

void CPostFx::loadShader(PostShader_t& shader, const std::string& file, const std::string& entry, EShaderKind kind,
                         std::vector<ShaderDefine_t> defines) {
    shader = {};
    shader.kind = kind;
    if (m_shaders != nullptr) {
        shader.id = m_shaders->load(file, {.kind = kind, .entry = entry, .defines = std::move(defines)});
    }
}

// Finds what each register of a compute shader stands for. "": all of it is known.
std::string CPostFx::matchCompute(PostShader_t& shader, const ShaderReflection_t& reflection) const {
    shader.slots.clear();
    shader.blocks.clear();
    for (const ShaderResource_t& texture : reflection.textures) {
        const auto found = std::ranges::find(shader.names, texture.name);
        if (found == shader.names.end()) {
            return "the pass has no texture '" + texture.name + "': declare what it reads with POST_IMAGE of postfx_compute.hlsli";
        }
        shader.slots.push_back(static_cast<uint32_t>(found - shader.names.begin()));
    }
    if (reflection.writeTextureCount() != 1 || reflection.storageBufferCount() != 0) {
        return "a compute pass writes the target of postfx_compute.hlsli, and no other texture or buffer";
    }
    for (const ShaderUniformBlock_t& block : reflection.uniformBlocks) {
        const EPostBlock kind = blockOf(block.name);
        if (std::ranges::contains(shader.blocks, kind)) {
            return "the uniform block '" + block.name + "' is one too many: a pass has one of its own";
        }
        if (kind == EPostBlock::kOwn && !shader.setup) {
            return "nothing fills the uniform block '" + block.name + "': the pass has no setup function";
        }
        shader.blocks.push_back(kind);
        if (kind == EPostBlock::kOwn) {
            shader.blockBytes = block.size;
        }
    }
    shader.threads = reflection.threadCount;
    return {};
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

    const EShaderStage stage = stageOf(shader.kind);
    std::string error;
    const GpuShaderHandle_t created = makeGpuShader(*m_graphics, *m_shaders, shader.id, stage, "postfx", error);
    if (!created.valid()) {
        fail("shader: " + error);
        return;
    }
    const ShaderReflection_t& reflection = *m_shaders->reflection(shader.id);
    if (shader.kind == EShaderKind::kCompute) {
        PostShader_t next = shader;
        next.gpu = created;
        next.samplerCount = reflection.samplerCount();
        next.blockBytes = 0;
        error = matchCompute(next, reflection);
        if (error.empty()) {
            next.pipeline = m_graphics->createComputePipeline({.shader = created, .debugName = "postfx"});
            error = next.pipeline.valid() ? "" : m_graphics->lastError();
        }
        if (!error.empty()) {  // the pipeline of an earlier version stays
            const ShaderInfo_t info = m_shaders->info(shader.id);
            fail("shader: " + info.name + " (" + info.options.entry + "): " + error);
            m_graphics->destroy(created);
            return;
        }
        m_graphics->destroy(shader.pipeline);
        m_graphics->destroy(shader.gpu);
        shader = std::move(next);
        return;
    }
    const GpuShaderHandle_t old = std::exchange(shader.gpu, created);
    shader.samplerCount = reflection.samplerCount();
    shader.blockBytes = 0;
    for (const ShaderUniformBlock_t& block : reflection.uniformBlocks) {
        if (block.slot == 1) {
            shader.blockBytes = block.size;
        }
    }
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
    ++m_frameCount;
    dropKept([&](const PostKept_t& kept) { return m_frameCount - kept.frame > kKeptIdleFrames; });
}

bool CPostFx::shaderReady(const PostShader_t& shader) const {
    return shader.gpu.valid();
}

bool CPostFx::shadersReady(const PostEffect_t& effect) const {
    const std::span shaders = std::span{effect.shaders}.subspan(effect.imagesOnly ? 1 : 0);
    return std::ranges::all_of(shaders, [this](const PostShader_t& s) { return shaderReady(s); });
}

bool CPostFx::builtinsReady() const {
    if (!shaderReady(m_vertex) || !shaderReady(m_copy)) {
        return false;
    }
    return std::ranges::all_of(m_effects, [this](const PostEffect_t& effect) { return effect.var.empty() || shadersReady(effect); });
}

bool CPostFx::ready() const {
    if (!builtinsReady()) {
        return false;
    }
    return std::ranges::all_of(m_effects, [this](const PostEffect_t& effect) { return shadersReady(effect); });
}

bool CPostFx::effectReady(std::string_view effect) const {
    const int32_t index = findEffect(effect);
    return index >= 0 && shaderReady(m_vertex) && shaderReady(m_copy) && shadersReady(m_effects[static_cast<std::size_t>(index)]);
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

PostImage_t CPostFx::acquire(uint32_t width, uint32_t height, EGpuFormat format, bool compute, uint32_t depth) {
    PostImage_t image{.width = width, .height = height, .format = format, .pooled = true, .depth = depth};
    for (PostTarget_t& target : m_targets) {
        if (!target.inUse && target.width == width && target.height == height && target.format == format &&
            target.compute == compute && target.depth == depth) {
            target.inUse = true;
            target.lastUse = m_renderCount;
            image.texture = target.texture;
            return image;
        }
    }
    image.texture = m_graphics->createTexture({.width = width,
                                               .height = height,
                                               .format = format,
                                               .usage = EGpuTextureUsage::kSampled |
                                                        (compute ? EGpuTextureUsage::kStorageWrite : EGpuTextureUsage::kColorTarget),
                                               .debugName = "postfx target",
                                               .type = depth > 1 ? EGpuTextureType::k3d : EGpuTextureType::kAuto,
                                               .depth = depth},
                                              {});
    if (!image.texture.valid()) {
        fail(std::string{"target creation failed: "} + m_graphics->lastError());
        return image;
    }
    m_targets.push_back({.texture = image.texture,
                         .width = width,
                         .height = height,
                         .format = format,
                         .depth = depth,
                         .compute = compute,
                         .inUse = true,
                         .lastUse = m_renderCount});
    return image;
}

void CPostFx::release(const PostImage_t& image) {
    if (!image.pooled) {
        return;
    }
    for (PostTarget_t& target : m_targets) {
        if (target.texture == image.texture) {
            target.inUse = false;
            target.lastUse = m_renderCount;  // a kept image was made in an earlier render
        }
    }
}

// Frees the image now: nobody will ask for its size again.
void CPostFx::discard(const PostImage_t& image) {
    std::erase_if(m_targets, [&](const PostTarget_t& target) { return target.texture == image.texture; });
    m_graphics->destroy(image.texture);
    countTargets();
}

void CPostFx::trimTargets() {
    std::erase_if(m_targets, [&](const PostTarget_t& target) {
        if (target.inUse || m_renderCount - target.lastUse < kTargetIdleRenders) {
            return false;
        }
        m_graphics->destroy(target.texture);
        return true;
    });
    countTargets();
}

void CPostFx::countTargets() {
    m_stats.targets = static_cast<uint32_t>(m_targets.size());
    m_stats.targetBytes = 0;
    for (const PostTarget_t& target : m_targets) {
        m_stats.targetBytes += uint64_t{target.width} * target.height * target.depth * bytesPerPixel(target.format);
    }
}

// --- kept images ------------------------------------------------------------

void CPostFx::dropKept(const std::function<bool(const PostKept_t&)>& condition) {
    std::erase_if(m_kept, [&](const PostKept_t& kept) {
        if (!condition(kept)) {
            return false;
        }
        discard(kept.image);
        return true;
    });
}

// Of the view being drawn.
PostKept_t* CPostFx::findKept(uint32_t effect, uint32_t pass) {
    const PostRenderDesc_t& desc = *m_frame.desc;
    const auto found = std::ranges::find_if(m_kept, [&](const PostKept_t& kept) {
        return kept.stack == desc.stack && kept.historyId == desc.historyId && kept.effect == effect && kept.pass == pass;
    });
    return found != m_kept.end() ? &*found : nullptr;
}

// Last frame's images of the effect's kept passes. sizes: of every pre-pass in this frame. All of them or none: valid is
// false and every image is 0 when one is missing.
std::vector<PostImage_t> CPostFx::keptImages(uint32_t effect, std::span<const glm::uvec2> sizes, bool& valid) {
    const std::vector<uint32_t>& passes = m_effects[effect].kept;
    std::vector<PostImage_t> images;
    valid = m_frame.desc->historyValid && m_frame.desc->historyId != 0;
    for (const uint32_t pass : passes) {
        const PostKept_t* kept = valid ? findKept(effect, pass) : nullptr;
        valid = kept != nullptr && glm::uvec2{kept->image.width, kept->image.height} == sizes[pass];
        if (!valid) {
            break;
        }
        images.push_back(kept->image);
    }
    if (!valid) {
        images.clear();
        for (const uint32_t pass : passes) {
            const uint32_t depth = m_effects[effect].prePasses[pass].depth;
            images.push_back({.texture = depth > 1 ? m_zeroVolume : m_zero, .width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm,
                              .depth = depth});
        }
    }
    return images;
}

// Holds the image for the next frame of the view. The one it replaces goes back to the pool, where that frame finds it.
void CPostFx::keep(uint32_t effect, uint32_t pass, const PostImage_t& image) {
    PostKept_t* kept = findKept(effect, pass);
    if (kept == nullptr) {
        m_kept.push_back({.stack = m_frame.desc->stack, .historyId = m_frame.desc->historyId, .effect = effect, .pass = pass});
        kept = &m_kept.back();
    } else if (kept->image.width == image.width && kept->image.height == image.height) {
        release(kept->image);
    } else {
        discard(kept->image);
    }
    kept->image = image;
    kept->render = m_renderCount;
    kept->frame = m_frameCount;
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

bool CPostFx::effectRuns(const PostSetting_t& setting, bool hasDepth) const {
    const PostEffect_t& effect = m_effects[setting.effect];
    if (!setting.enabled || !varOn(effect.var) || (effect.requiresDepth && !hasDepth)) {
        return false;
    }
    return shadersReady(effect);
}

bool CPostFx::readBy(std::span<const PostSetting_t* const> effects, std::string_view image) const {
    return !image.empty() && std::ranges::any_of(effects, [&](const PostSetting_t* setting) {
        return std::ranges::contains(m_effects[setting->effect].reads, image, &PostRead_t::image);
    });
}

// The effects of the resolved stack that a render would run, in order.
std::vector<const PostSetting_t*> CPostFx::effectsToRun(const PostStack_t& stack, bool hasDepth, bool light) {
    std::vector<const PostSetting_t*> active;
    if (!builtinsReady() || !varOn("postfx_enable")) {
        return active;
    }
    for (const PostSetting_t& setting : stack.resolved) {
        if ((m_effects[setting.effect].stage == EPostStage::kLight) == light && effectRuns(setting, hasDepth)) {
            active.push_back(&setting);
        }
    }
    dropLateScene(active);
    reportUnserved(active);
    dropUnread(active);
    return active;
}

// Once an effect has drawn the picture at the size of the output, none can run at the size of the scene.
void CPostFx::dropLateScene(std::vector<const PostSetting_t*>& active) {
    const PostEffect_t* enlarged = nullptr;
    std::erase_if(active, [&](const PostSetting_t* setting) {
        PostEffect_t& effect = m_effects[setting->effect];
        if (effect.stage == EPostStage::kOutput) {
            enlarged = enlarged == nullptr && !effect.imagesOnly ? &effect : enlarged;
            return false;
        }
        if (enlarged != nullptr && !effect.stageReported) {
            effect.stageReported = true;
            fail(std::format("effect '{}' (kScene) is skipped: '{}' (kOutput) runs before it (setOrder)", effect.name, enlarged->name));
        }
        return enlarged != nullptr;
    });
}

PostNeeds_t CPostFx::needs(PostStackId_t stack, const glm::vec3& position) {
    PostNeeds_t needs;
    const PostStack_t* found = findStack(stack);
    if (m_graphics == nullptr || found == nullptr) {
        return needs;
    }
    resolve(stack, position);
    needs.light = !effectsToRun(*found, true, true).empty();
    for (const PostSetting_t* setting : effectsToRun(*found, true, false)) {
        const PostEffect_t& effect = m_effects[setting->effect];
        needs.flags = needs.flags | effect.needs;
        if (hasFlag(effect.needs, EPostNeed::kJitter)) {
            needs.jitterSamples = std::max(needs.jitterSamples, effect.jitterSamples);
        }
    }
    return needs;
}

// A publisher that is off is fine (the fallback). One that runs too late, or that nobody registered, is a mistake.
void CPostFx::reportUnserved(std::span<const PostSetting_t* const> active) {
    for (std::size_t i = 0; i < active.size(); ++i) {
        PostEffect_t& effect = m_effects[active[i]->effect];
        for (PostRead_t& read : effect.reads) {
            const auto publishes = [&](const PostEffect_t& other) {
                return std::ranges::contains(other.prePasses, read.image, &PostPassDesc_t::publish);
            };
            const auto first = std::ranges::find_if(active, [&](const PostSetting_t* other) { return publishes(m_effects[other->effect]); });
            const bool late = first != active.end() && static_cast<std::size_t>(first - active.begin()) > i;
            const bool unknown = first == active.end() && std::ranges::none_of(m_effects, publishes);
            if (read.reported || (!late && (!unknown || read.optional))) {
                continue;
            }
            read.reported = true;
            fail(std::format("effect '{}' reads image '{}', {}: the fallback {} is used", effect.name, read.image,
                             late ? "but '" + m_effects[(*first)->effect].name + "', which publishes it, runs after it (setOrder)"
                                  : "which no registered effect publishes",
                             read.value));
        }
    }
}

// An effect that only makes images needs a reader after it. From the back, so that a chain of them goes as a whole; the
// last effect that stays always draws the picture.
void CPostFx::dropUnread(std::vector<const PostSetting_t*>& active) const {
    for (std::size_t i = active.size(); i-- > 0;) {
        const PostEffect_t& effect = m_effects[active[i]->effect];
        const std::span later = std::span<const PostSetting_t* const>{active}.subspan(i + 1);
        // The lit shaders read the last image of this name.
        const bool lightReads = std::ranges::none_of(later, [this](const PostSetting_t* setting) {
            return std::ranges::contains(m_effects[setting->effect].prePasses, kPostLightOcclusion, &PostPassDesc_t::publish);
        });
        if (effect.imagesOnly && std::ranges::none_of(effect.prePasses, [&](const PostPassDesc_t& pass) {
                return readBy(later, pass.publish) || (lightReads && pass.publish == kPostLightOcclusion);
            })) {
            active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
}

void CPostFx::releasePublished() {
    for (const PostPublished_t& published : m_published) {
        release(published.image);
    }
    m_published.clear();
}

void CPostFx::beginRender() {
    m_stats.passes = 0;
    m_stats.effects = 0;
    m_stats.pixelsShaded = 0;
    m_stats.copied = false;
    ++m_renderCount;
}

GpuTextureHandle_t CPostFx::renderLight(const PostRenderDesc_t& desc) {
    const PostStack_t* stack = findStack(desc.stack);
    const GpuTextureInfo_t info = m_graphics != nullptr ? m_graphics->textureInfo(desc.depth) : GpuTextureInfo_t{};
    if (stack == nullptr || info.width == 0) {
        return {};
    }
    releasePublished();  // of a renderLight() without its render()
    beginRender();
    m_lightRan = true;
    m_frame = {.depth = desc.depth,
               .inputSize = {info.width, info.height},
               .outputSize = {info.width, info.height},
               .hasDepth = true,
               .time = desc.time,
               .quality = quality(),
               .camera = desc.camera,
               .desc = &desc};
    resolve(desc.stack, desc.camera.position);
    const std::vector<const PostSetting_t*> active = effectsToRun(*stack, true, true);
    m_graphics->pushDebugGroup("postfx light");
    const PostImage_t nothing{.texture = m_white, .width = info.width, .height = info.height, .format = EGpuFormat::kRgba8Unorm};
    for (std::size_t i = 0; i < active.size(); ++i) {
        runEffect(*active[i], std::span{active}.subspan(i + 1), nothing, {});
        ++m_stats.effects;
    }
    m_graphics->popDebugGroup();
    m_frame.desc = nullptr;
    const auto made = std::ranges::find(m_published, std::string_view{kPostLightOcclusion}, &PostPublished_t::name);
    return made != m_published.end() ? made->image.texture : GpuTextureHandle_t{};
}

void CPostFx::render(const PostRenderDesc_t& desc) {
    if (!std::exchange(m_lightRan, false)) {
        beginRender();
    }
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
    m_frame = {.depth = desc.depth,
               .inputSize = {inputInfo.width, inputInfo.height},
               .outputSize = {output.width, output.height},
               .hasDepth = desc.depth.valid() && m_graphics->textureInfo(desc.depth).width > 0,
               .time = desc.time,
               .quality = quality(),
               .camera = desc.camera,
               .desc = &desc};

    std::vector<const PostSetting_t*> active;
    if (const PostStack_t* stack = findStack(desc.stack)) {
        resolve(desc.stack, desc.camera.position);
        active = effectsToRun(*stack, m_frame.hasDepth, false);
    }

    m_graphics->pushDebugGroup("postfx");
    if (active.empty()) {
        copy(input, output);
        m_stats.copied = true;
    }
    PostImage_t source = input;
    for (std::size_t i = 0; i < active.size(); ++i) {
        const std::span later = std::span<const PostSetting_t* const>{active}.subspan(i + 1);
        if (m_effects[active[i]->effect].imagesOnly) {
            runEffect(*active[i], later, source, {});
            ++m_stats.effects;
            continue;
        }
        const bool scene = m_effects[active[i]->effect].stage == EPostStage::kScene;
        const PostImage_t& size = scene ? input : output;
        const bool last = i + 1 == active.size() && size.width == output.width && size.height == output.height;
        const PostImage_t target = last ? output : acquire(size.width, size.height);
        if (!target.texture.valid()) {
            break;
        }
        runEffect(*active[i], later, source, target);
        ++m_stats.effects;
        release(source);
        source = target;
    }
    if (!active.empty() && source.texture != output.texture) {
        copy(source, output);  // the picture still has the size of the scene, or a target failed
        release(source);
    }
    releasePublished();
    if (desc.historyId != 0) { // of passes that did not run in this frame
        dropKept([&](const PostKept_t& kept) {
            return kept.stack == desc.stack && kept.historyId == desc.historyId && kept.render != m_renderCount;
        });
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

void CPostFx::runEffect(const PostSetting_t& setting, std::span<const PostSetting_t* const> later, const PostImage_t& source,
                        const PostImage_t& target) {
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
    runPasses(setting.effect, later,
              {.shader = &effect.shaders[0], .source = source, .target = target, .textures = textures, .params = &params,
               .name = effect.name.c_str(), .sunShadow = effect.sunShadow, .viewMatrices = effect.viewMatrices});
}

// The images the effect reads from others, in the order of its reads.
std::vector<PostImage_t> CPostFx::readImages(const PostEffect_t& effect) const {
    std::vector<PostImage_t> images;
    for (const PostRead_t& read : effect.reads) {
        const auto found = std::ranges::find(m_published, std::string_view{read.image}, &PostPublished_t::name);
        images.push_back(found != m_published.end()
                             ? found->image
                             : PostImage_t{.texture = read.fallback, .width = 1, .height = 1, .format = EGpuFormat::kRgba16Float});
    }
    return images;
}

PostImage_t CPostFx::sceneImage(GpuTextureHandle_t texture, GpuTextureHandle_t missing) const {
    const GpuTextureInfo_t info = m_graphics->textureInfo(texture);
    PostImage_t image{.texture = missing, .width = 1, .height = 1, .format = EGpuFormat::kRgba16Float, .unfiltered = true};
    if (info.width > 0) {
        image.texture = texture;
        image.width = info.width;
        image.height = info.height;
        image.format = info.format;
    }
    return image;
}

// Keeps the image until the end of this render(), in place of an earlier one of the name.
void CPostFx::publish(std::string_view name, const PostImage_t& image) {
    const auto found = std::ranges::find(m_published, name, &PostPublished_t::name);
    if (found == m_published.end()) {
        m_published.push_back({.name = name, .image = image});
        return;
    }
    release(found->image);
    found->image = image;
}

// Lets the pass fill its own uniform block. Returns the bytes to bind; 0: the pass is skipped.
uint32_t CPostFx::setupPass(const PostEffect_t& effect, const PostPassDesc_t& desc, const PostPass_t& pass, glm::uvec2 size,
                            std::span<std::byte> block) {
    std::vector<glm::uvec2> imageSizes;
    for (const PostImage_t& image : pass.images) {
        imageSizes.emplace_back(image.width, image.height);
    }
    const uint32_t used = desc.setup({.inputSize = {pass.source.width, pass.source.height},
                                      .outputSize = size,
                                      .quality = m_frame.quality,
                                      .postfx = this,
                                      .stack = m_frame.desc->stack,
                                      .frame = m_frame.desc,
                                      .imageSizes = imageSizes,
                                      .historyValid = pass.historyValid,
                                      .effect = effect.name},
                                     block, desc.user);
    if (used > block.size()) {
        fail(std::format("effect '{}': the setup of pass '{}' returned {} bytes, at most {}: the pass is skipped", effect.name,
                         desc.entry, used, block.size()));
        return 0;
    }
    // The shader may declare more than was filled: the rest is 0.
    return used == 0 ? 0 : std::min(std::max(used, pass.shader->blockBytes), static_cast<uint32_t>(block.size()));
}

// The effect's pre-passes, each into its own image, then its own pass `last`.
void CPostFx::runPasses(uint32_t index, std::span<const PostSetting_t* const> later, PostPass_t last) {
    const PostEffect_t& effect = m_effects[index];
    std::vector<glm::uvec2> sizes;
    for (const PostPassDesc_t& desc : effect.prePasses) {
        const glm::uvec2 full = desc.outputSize   ? m_frame.outputSize
                                : desc.sourceSize ? glm::uvec2{last.source.width, last.source.height}
                                                  : m_frame.inputSize;
        sizes.emplace_back(passExtent(desc.width, full.x, desc, desc.widthHalvings), passExtent(desc.height, full.y, desc, desc.heightHalvings));
    }
    const std::vector<PostImage_t> kept = keptImages(index, sizes, last.historyValid);
    const std::vector<PostImage_t> reads = readImages(effect);
    std::vector<PostImage_t> images;  // one per pre-pass; without a texture: skipped
    const auto bound = [&](const std::vector<uint32_t>& wanted) {
        std::vector<PostImage_t> list = wanted.empty() ? images : std::vector<PostImage_t>{};
        for (const uint32_t image : wanted) {
            list.push_back(images[image]);
        }
        if (hasFlag(effect.needs, EPostNeed::kSurface)) {
            list.push_back(sceneImage(m_frame.desc->surface, m_noSurface));
        }
        if (hasFlag(effect.needs, EPostNeed::kMotion)) {
            list.push_back(sceneImage(m_frame.desc->motion, m_zero));
        }
        if (hasFlag(effect.needs, EPostNeed::kOpaque)) {
            const GpuTextureHandle_t opaque = m_frame.desc->opaque;
            list.push_back(sceneImage(opaque.valid() ? opaque : m_frame.desc->input, m_white));
        }
        list.insert(list.end(), reads.begin(), reads.end());
        list.insert(list.end(), kept.begin(), kept.end());
        return list;
    };
    bool failed = false;
    for (std::size_t i = 0; i < effect.prePasses.size(); ++i) {
        const PostPassDesc_t& desc = effect.prePasses[i];
        const glm::uvec2 size = sizes[i];
        const std::vector<PostImage_t> passImages = bound(desc.images);
        PostPass_t pass = last;
        pass.shader = &effect.shaders[i + 1];
        pass.images = passImages;
        alignas(16) std::array<std::byte, kGpuMaxUniformBytes> block;
        if (desc.setup != nullptr) {
            block.fill(std::byte{0});
            const uint32_t bytes = setupPass(effect, desc, pass, size, block);
            if (bytes == 0) {
                images.push_back({.depth = desc.depth});
                continue;
            }
            pass.block = std::span{block}.first(bytes);
        }
        pass.target = acquire(size.x, size.y, desc.format == EGpuFormat::kUndefined ? kIntermediateFormat : desc.format, desc.compute,
                              desc.depth);
        images.push_back(pass.target);
        failed = !pass.target.texture.valid();
        if (failed) {
            break;
        }
        if (desc.compute) {
            dispatch(pass);
        } else {
            draw(pass);
        }
    }
    if (!effect.imagesOnly) {
        if (failed) {
            copy(last.source, last.target);
        } else {
            const std::vector<PostImage_t> lastImages = bound(effect.images);
            last.images = lastImages;
            draw(last);
        }
    }
    for (std::size_t i = 0; i < images.size(); ++i) {
        const PostPassDesc_t& desc = effect.prePasses[i];
        PostImage_t image = images[i];
        const bool made = !failed && image.texture.valid();
        if (made && desc.keep && m_frame.desc->historyId != 0) {
            keep(index, static_cast<uint32_t>(i), image);
            image.pooled = false;  // the view holds it, whoever else reads it
        }
        if (made && (desc.publish == kPostLightOcclusion || readBy(later, desc.publish))) {
            publish(desc.publish, image);
        } else {
            release(image);
        }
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
    m_graphics->bindTexture(EShaderStage::kFragment, kPostSunAtlasSlot, shadowed ? sun.atlas : m_white, m_pointSampler);
}

void CPostFx::bindView(EShaderStage stage, uint32_t slot) {
    const PostRenderDesc_t& desc = *m_frame.desc;
    const ViewUniforms_t uniforms{.view = desc.view,
                                  .projection = desc.projection,
                                  .inverseView = glm::inverse(desc.view),
                                  .inverseProjection = glm::inverse(desc.projection),
                                  .previousView = desc.previousView,
                                  .previousProjection = desc.previousProjection,
                                  .jitter = glm::vec4{desc.jitter, desc.previousJitter}};
    m_graphics->setUniforms(stage, slot, uniforms);
}

FrameUniforms_t CPostFx::frameUniforms(const PostPass_t& pass) const {
    return {
        .size = sizeVector(pass.target),
        .source = sizeVector(pass.source),
        .time = {m_frame.time, static_cast<float>(m_frame.quality), m_frame.hasDepth ? 1.0f : 0.0f, pass.target.encode ? 1.0f : 0.0f},
        .camera = {m_frame.camera.nearPlane, m_frame.camera.farPlane, m_frame.camera.orthographic ? 1.0f : 0.0f,
                   pass.historyValid ? 1.0f : 0.0f},
    };
}

// image: the slot that a fragment pass has it at (postfx_common.hlsli). White when there is none.
void CPostFx::bindImage(const PostPass_t& pass, EShaderStage stage, uint32_t slot, uint32_t image) {
    if (image == 0) {
        m_graphics->bindTexture(stage, slot, pass.source.texture, m_linearSampler);
        return;
    }
    if (image == 1) {
        m_graphics->bindTexture(stage, slot, m_frame.hasDepth ? m_frame.depth : m_white, m_pointSampler);
        return;
    }
    const uint32_t index = image - 2;
    GpuTextureHandle_t texture = index < kPostMaxTextures ? pass.textures[index] : GpuTextureHandle_t{};
    GpuTextureHandle_t missing = m_white;
    GpuSamplerHandle_t sampler = m_linearSampler;
    if (image >= kPostPassImageSlot && image - kPostPassImageSlot < pass.images.size()) {
        const PostImage_t& read = pass.images[image - kPostPassImageSlot];
        texture = read.texture;
        missing = read.depth > 1 ? m_whiteVolume : m_white;
        sampler = read.unfiltered || isFloat32Format(read.format) ? m_pointSampler : m_linearSampler;
    }
    if (!texture.valid() || m_graphics->textureInfo(texture).width == 0) {
        texture = missing;
    }
    m_graphics->bindTexture(stage, slot, texture, sampler);
}

// A compute pass: as many thread groups as cover the image.
void CPostFx::dispatch(const PostPass_t& pass) {
    const PostShader_t& shader = *pass.shader;
    constexpr EShaderStage kStage = EShaderStage::kCompute;
    m_graphics->beginComputePass({.textures = {pass.target.texture}, .textureCount = 1, .debugName = pass.name});
    m_graphics->bindComputePipeline(shader.pipeline);
    for (uint32_t slot = 0; slot < shader.blocks.size(); ++slot) {
        switch (shader.blocks[slot]) {
            case EPostBlock::kFrame: m_graphics->setUniforms(kStage, slot, frameUniforms(pass)); break;
            case EPostBlock::kParams: m_graphics->setUniforms(kStage, slot, *pass.params); break;
            case EPostBlock::kView: bindView(kStage, slot); break;
            case EPostBlock::kOwn: m_graphics->setUniformBytes(kStage, slot, pass.block); break;
        }
    }
    for (uint32_t slot = 0; slot < shader.slots.size(); ++slot) {
        bindImage(pass, kStage, slot, shader.slots[slot]);
    }
    const auto groups = [](uint32_t pixels, uint32_t threads) { return (pixels + threads - 1) / std::max(threads, 1u); };
    m_graphics->dispatch(groups(pass.target.width, shader.threads[0]), groups(pass.target.height, shader.threads[1]),
                         groups(pass.target.depth, shader.threads[2]));
    m_graphics->endComputePass();
    ++m_stats.passes;
    m_stats.pixelsShaded += uint64_t{pass.target.width} * pass.target.height * pass.target.depth;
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

    m_graphics->setUniforms(EShaderStage::kFragment, 0, frameUniforms(pass));
    if (pass.block.empty()) {
        m_graphics->setUniforms(EShaderStage::kFragment, 1, *pass.params);
    } else {
        m_graphics->setUniformBytes(EShaderStage::kFragment, 1, pass.block);
    }

    for (uint32_t slot = 0; slot < pass.shader->samplerCount; ++slot) {
        bindImage(pass, EShaderStage::kFragment, slot, slot);
    }
    if (pass.sunShadow) {
        bindSun();
    }
    if (pass.viewMatrices) {
        bindView(EShaderStage::kFragment, kViewUniformSlot);
    }
    m_graphics->draw(3, 1, 0);
    m_graphics->endRenderPass();
    ++m_stats.passes;
    m_stats.pixelsShaded += uint64_t{pass.target.width} * pass.target.height;
}

}  // namespace zigzag
