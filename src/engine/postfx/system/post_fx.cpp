#include "engine/postfx/system/post_fx.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iterator>
#include <numeric>
#include <span>
#include <string>
#include <utility>

#include <glm/common.hpp>
#include <glm/geometric.hpp>

namespace zigzag {

namespace {

constexpr float kLargestHalf = 65504.0f;

PostParamDesc_t floatParam(std::string name, float value) {
    return {.name = std::move(name), .type = EPostParamType::kFloat, .defaultValue = value};
}

PostParamDesc_t intParam(std::string name, int value) {
    return {.name = std::move(name), .type = EPostParamType::kInt, .defaultValue = value};
}

PostParamDesc_t colorParam(std::string name, const glm::vec4& value) {
    return {.name = std::move(name), .type = EPostParamType::kColor, .defaultValue = value};
}

PostParamDesc_t textureParam(std::string name) {
    return {.name = std::move(name), .type = EPostParamType::kTexture, .defaultValue = GpuTextureHandle_t{}};
}

PostEffect_t builtin(std::string name, EPostPasses passes, std::string file, std::vector<std::string> entries,
                     std::vector<PostParamDesc_t> params, bool requiresDepth = false) {
    PostEffect_t effect;
    effect.var = "postfx_" + name;
    effect.name = std::move(name);
    effect.passes = passes;
    effect.shaderFile = std::move(file);
    effect.entries = std::move(entries);
    effect.params = std::move(params);
    effect.requiresDepth = requiresDepth;
    return effect;
}

PostEffect_t single(std::string name, std::string file, std::vector<PostParamDesc_t> params) {
    std::string entry = "fragment_" + name;
    return builtin(std::move(name), EPostPasses::kSingle, std::move(file), {std::move(entry)}, std::move(params));
}

// The palette's default: four greens (a handheld console look), linear.
std::vector<PostParamDesc_t> paletteParams() {
    const std::array<glm::vec4, 4> greens{glm::vec4{0.006f, 0.037f, 0.006f, 1.0f}, glm::vec4{0.030f, 0.120f, 0.030f, 1.0f},
                                          glm::vec4{0.270f, 0.400f, 0.006f, 1.0f}, glm::vec4{0.330f, 0.510f, 0.006f, 1.0f}};
    std::vector<PostParamDesc_t> params{intParam("count", 4)};
    for (int i = 0; i < 16; ++i) {
        params.push_back(colorParam("color" + std::to_string(i), i < 4 ? greens[i] : glm::vec4{0.0f, 0.0f, 0.0f, 1.0f}));
    }
    return params;
}

// Which PostValue_t alternative a parameter type holds.
std::size_t alternativeOf(EPostParamType type) {
    switch (type) {
        case EPostParamType::kFloat: return 0;
        case EPostParamType::kInt: return 1;
        case EPostParamType::kVec4:
        case EPostParamType::kColor: return 2;
        case EPostParamType::kTexture: return 3;
    }
    return 0;
}

// 1 inside the shape, falling to 0 over the blend distance outside, times the volume's weight.
float volumeWeight(const PostVolumeDesc_t& desc, const glm::vec3& position) {
    const float weight = std::clamp(desc.weight, 0.0f, 1.0f);
    float distance = 0.0f;
    switch (desc.shape) {
        case EPostVolumeShape::kGlobal: return weight;
        case EPostVolumeShape::kBox:
            distance = glm::length(glm::max(glm::abs(position - desc.center) - desc.halfExtents, glm::vec3{0.0f}));
            break;
        case EPostVolumeShape::kSphere:
            distance = std::max(glm::length(position - desc.center) - desc.radius, 0.0f);
            break;
    }
    if (distance <= 0.0f) {
        return weight;
    }
    if (desc.blendDistance > 0.0f && distance < desc.blendDistance) {
        return (1.0f - distance / desc.blendDistance) * weight;
    }
    return 0.0f;
}

void blendValue(PostValue_t& into, const PostValue_t& over, float weight) {
    if (float* f = std::get_if<float>(&into)) {
        *f += (std::get<float>(over) - *f) * weight;
    } else if (glm::vec4* v = std::get_if<glm::vec4>(&into)) {
        *v += (std::get<glm::vec4>(over) - *v) * weight;
    } else if (weight >= 0.5f) {
        into = over;
    }
}

PostSetting_t* settingOf(std::vector<PostSetting_t>& settings, uint32_t effect) {
    auto it = std::ranges::find(settings, effect, &PostSetting_t::effect);
    return it != settings.end() ? &*it : nullptr;
}

const PostSetting_t* settingOf(const std::vector<PostSetting_t>& settings, uint32_t effect) {
    auto it = std::ranges::find(settings, effect, &PostSetting_t::effect);
    return it != settings.end() ? &*it : nullptr;
}

// Where an effect goes in a list ordered by effect index: before / after `relative` (-1: the start / the end).
template <typename List, typename IndexOf>
std::size_t insertPosition(const List& list, EPostPlace place, int32_t relative, IndexOf indexOf) {
    if (relative < 0) {
        return place == EPostPlace::kBefore ? 0 : list.size();
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (indexOf(list[i]) == static_cast<uint32_t>(relative)) {
            return place == EPostPlace::kBefore ? i : i + 1;
        }
    }
    return list.size();
}

// How many pre-pass images a pass binds. drawnBefore: the pre-passes that run before it.
std::size_t imageCount(const std::vector<uint32_t>& images, std::size_t drawnBefore) {
    return images.empty() ? drawnBefore : images.size();
}

// The pre-passes a pass reads, in its order.
std::vector<uint32_t> imagesOf(const std::vector<uint32_t>& images, std::size_t drawnBefore) {
    if (!images.empty()) {
        return images;
    }
    std::vector<uint32_t> all(drawnBefore);
    std::iota(all.begin(), all.end(), 0u);
    return all;
}

// The textures a pass may read, by their names in the shader, at the slots a fragment pass has them. The numbers in the names
// count the images of this pass.
std::vector<std::string> imageNames(const PostEffect_t& effect, std::span<const uint32_t> images) {
    std::vector<std::string> names{"postInput", "postDepth"};
    for (uint32_t i = 0; i < kPostMaxTextures; ++i) {
        names.push_back(std::format("postTexture{}", i));
    }
    names.emplace_back("postSunAtlas");
    const auto add = [&](const char* name, std::size_t index, uint32_t depth) {
        names.push_back(std::format("{}{}{}", name, index, depth > 1 ? "Volume" : ""));
    };
    for (std::size_t i = 0; i < images.size(); ++i) {
        add("postPass", i, effect.prePasses[images[i]].depth);
    }
    if (hasFlag(effect.needs, EPostNeed::kSurface)) {
        names.emplace_back("postSurface");
    }
    if (hasFlag(effect.needs, EPostNeed::kMotion)) {
        names.emplace_back("postMotion");
    }
    if (hasFlag(effect.needs, EPostNeed::kOpaque)) {
        names.emplace_back("postOpaque");
    }
    for (std::size_t i = 0; i < effect.reads.size(); ++i) {
        add("postRead", i, 1);
    }
    for (std::size_t i = 0; i < effect.kept.size(); ++i) {
        add("postKept", i, effect.prePasses[effect.kept[i]].depth);
    }
    return names;
}

// Where the surface, the motion, the opaque picture, the reads and the kept images are bound differs from pass to pass, and which
// of the images are 3D: postfx_surface.hlsli, postfx_motion.hlsli, postfx_opaque.hlsli, postfx_inputs.hlsli and
// postfx_passes.hlsli declare them from here.
std::vector<ShaderDefine_t> fragmentDefines(const PostEffect_t& effect, std::span<const uint32_t> images) {
    std::vector<ShaderDefine_t> defines;
    for (std::size_t i = 0; i < images.size(); ++i) {
        if (effect.prePasses[images[i]].depth > 1) {
            defines.push_back({.name = std::format("ZIGZAG_POST_PASS{}_VOLUME", i)});
        }
    }
    std::size_t slot = kPostPassImageSlot + images.size();
    if (hasFlag(effect.needs, EPostNeed::kSurface)) {
        defines.push_back({.name = "ZIGZAG_POST_SURFACE", .value = std::to_string(slot++)});
    }
    if (hasFlag(effect.needs, EPostNeed::kMotion)) {
        defines.push_back({.name = "ZIGZAG_POST_MOTION", .value = std::to_string(slot++)});
    }
    if (hasFlag(effect.needs, EPostNeed::kOpaque)) {
        defines.push_back({.name = "ZIGZAG_POST_OPAQUE", .value = std::to_string(slot++)});
    }
    for (std::size_t i = 0; i < effect.reads.size(); ++i) {
        defines.push_back({.name = "ZIGZAG_POST_READ" + std::to_string(i), .value = std::to_string(slot++)});
    }
    for (std::size_t i = 0; i < effect.kept.size(); ++i) {
        const bool volume = effect.prePasses[effect.kept[i]].depth > 1;
        defines.push_back({.name = std::format("ZIGZAG_POST_KEPT{}{}", i, volume ? "_VOLUME" : ""), .value = std::to_string(slot++)});
    }
    return defines;
}

// "": the images a pass reads are fine. A compute pass binds only what its shader names.
std::string imagesFault(const PostEffectDesc_t& effect, const std::vector<uint32_t>& images, std::size_t drawnBefore, bool compute) {
    const std::size_t reads = effect.reads.size();
    const auto kept = static_cast<std::size_t>(std::ranges::count(effect.prePasses, true, &PostPassDesc_t::keep));
    const std::size_t surface = hasFlag(effect.needs, EPostNeed::kSurface) ? 1 : 0;
    const std::size_t motion = hasFlag(effect.needs, EPostNeed::kMotion) ? 1 : 0;
    const std::size_t opaque = hasFlag(effect.needs, EPostNeed::kOpaque) ? 1 : 0;
    for (const uint32_t image : images) {
        if (image >= drawnBefore) {
            return std::format("reads the image of pre-pass {}, which is not drawn before it", image);
        }
    }
    const std::size_t count = imageCount(images, drawnBefore);
    if (count > kPostMaxPassImages) {
        return std::format("reads {} pre-pass images, at most {}: list the ones it needs in 'images'", count, kPostMaxPassImages);
    }
    const std::size_t textures = kPostPassImageSlot + count + surface + motion + opaque + reads + kept;
    if (!compute && textures > kGpuMaxTextureSlots) {
        return std::format("needs {} textures, at most {} ({} fixed, {} pre-pass images, {}{}{}{} reads, {} kept images)", textures,
                           kGpuMaxTextureSlots, kPostPassImageSlot, count, surface > 0 ? "the surface, " : "",
                           motion > 0 ? "the motion, " : "", opaque > 0 ? "the opaque picture, " : "", reads, kept);
    }
    return {};
}

// "": the device can run the pass, if it is a compute pass, and only a compute pass has slices.
std::string computeFault(const PostPassDesc_t& pass, const IGraphics* graphics) {
    if (!pass.compute) {
        return pass.depth == 1 ? "" : "has a depth: only a compute pass makes a 3D image, of at least 1 slice";
    }
    if (pass.depth == 0 || (pass.depth > 1 && !pass.publish.empty())) {
        return "has a depth of 0, or publishes a 3D image: only passes of its own effect can read one";
    }
    if (graphics == nullptr) {
        return {};
    }
    if (!graphics->capabilities().compute) {
        return "is a compute pass, which this device cannot run";
    }
    if (pass.format != EGpuFormat::kUndefined &&
        (!graphics->supportsStorageWrite(pass.format) || !graphics->supportsFormat(pass.format, EGpuTextureUsage::kSampled))) {
        return "has a format that compute shaders cannot write on this device";
    }
    if (pass.depth > 1 && pass.depth > graphics->capabilities().maxTexture3dSize) {
        return std::format("has {} slices, this device allows {}", pass.depth, graphics->capabilities().maxTexture3dSize);
    }
    return {};
}

// "": the names an effect reads and publishes are fine.
std::string namesFault(const PostEffectDesc_t& desc) {
    for (std::size_t i = 0; i < desc.reads.size(); ++i) {
        const PostReadDesc_t& read = desc.reads[i];
        if (read.image.empty() || std::ranges::count(desc.reads, read.image, &PostReadDesc_t::image) > 1) {
            return std::format("read {} ('{}') has no image name, or one that is repeated", i, read.image);
        }
        if (!std::isfinite(read.fallback) || std::abs(read.fallback) > kLargestHalf) {
            return std::format("the fallback of '{}' is not a finite half float", read.image);
        }
        if (read.image != kPostLightOcclusion && std::ranges::contains(desc.prePasses, read.image, &PostPassDesc_t::publish)) {
            return std::format("it reads '{}', which it publishes itself: read a pre-pass through 'images'", read.image);
        }
    }
    for (const PostPassDesc_t& pass : desc.prePasses) {
        if (!pass.publish.empty() && std::ranges::count(desc.prePasses, pass.publish, &PostPassDesc_t::publish) > 1) {
            return std::format("two pre-passes publish '{}'", pass.publish);
        }
    }
    if (desc.imagesOnly && std::ranges::all_of(desc.prePasses, [](const PostPassDesc_t& pass) { return pass.publish.empty(); })) {
        return "it is 'imagesOnly' but publishes no image";
    }
    if (desc.stage != EPostStage::kLight && std::ranges::contains(desc.prePasses, kPostLightOcclusion, &PostPassDesc_t::publish)) {
        return std::format("it publishes '{}', which only an effect of the stage kLight can", kPostLightOcclusion);
    }
    return {};
}

// "": the effect has nothing that is not there yet before the scene is lit.
std::string lightFault(const PostEffectDesc_t& desc) {
    if (desc.stage != EPostStage::kLight) {
        return {};
    }
    if (!desc.imagesOnly) {
        return "it is of the stage kLight, where there is no picture to change: set imagesOnly";
    }
    if (desc.needs != EPostNeed::kNone && desc.needs != EPostNeed::kSurface) {
        return "it is of the stage kLight, which can only need kSurface: motion, jitter and the opaque picture come later";
    }
    return {};
}

}  // namespace

// --- lifecycle --------------------------------------------------------------

bool CPostFx::initialize(const PostFxDesc_t& desc) {
    shutdown();
    m_graphics = desc.graphics;
    m_shaders = desc.shaders;
    m_vars = desc.vars;
    if (m_graphics != nullptr && !createResources()) {
        releaseResources();
        m_graphics = nullptr;
        return false;
    }
    loadShader(m_vertex, "postfx_copy", "vertex_fullscreen", EShaderKind::kVertex);
    loadShader(m_copy, "postfx_copy", "fragment_copy", EShaderKind::kFragment);
    addBuiltinEffects();
    defineVars();
    return true;
}

void CPostFx::shutdown() {
    releaseResources();
    m_effects.clear();
    m_defaultOrder.clear();
    m_stacks.clear();
    m_volumes.clear();
    m_vertex = {};
    m_copy = {};
    m_stats = {};
    m_error.clear();
    m_graphics = nullptr;
    m_shaders = nullptr;
    m_vars = nullptr;
}

void CPostFx::addBuiltinEffects() {
    const glm::vec4 black{0.0f, 0.0f, 0.0f, 1.0f};
    const glm::vec4 white{1.0f};
    std::vector<PostEffect_t> effects;
    effects.push_back(builtin(kPostDepthOfField, EPostPasses::kDof, "postfx_dof",
                              {"fragment_prefilter", "fragment_blur", "fragment_composite"},
                              {floatParam("focusDistance", 10.0f), floatParam("focusRange", 5.0f), floatParam("maxRadius", 8.0f)},
                              true));
    effects.push_back(builtin(kPostBloom, EPostPasses::kBloom, "postfx_bloom",
                              {"fragment_prefilter", "fragment_downsample", "fragment_upsample", "fragment_composite"},
                              {floatParam("threshold", 1.0f), floatParam("intensity", 0.35f), floatParam("radius", 1.0f)}));
    effects.push_back(single(kPostExposure, "postfx_color", {floatParam("exposure", 1.0f)}));
    effects.push_back(single(kPostTonemap, "postfx_color", {intParam("mode", 0)}));
    effects.push_back(single(kPostGrading, "postfx_color",
                             {colorParam("lift", glm::vec4{0.0f}), colorParam("gamma", white), colorParam("gain", white),
                              floatParam("saturation", 1.0f), floatParam("contrast", 1.0f), floatParam("lutContribution", 1.0f),
                              textureParam("lut")}));
    effects.push_back(single(kPostOutline, "postfx_stylize",
                             {colorParam("color", black), floatParam("thickness", 1.0f), floatParam("depthThreshold", 0.1f),
                              floatParam("colorThreshold", 0.2f)}));
    effects.push_back(single(kPostFxaa, "postfx_fxaa",
                             {floatParam("subpixel", 0.75f), floatParam("edgeThreshold", 0.125f),
                              floatParam("edgeThresholdMin", 0.0312f)}));
    effects.push_back(single(kPostPixelate, "postfx_stylize", {floatParam("cellSize", 4.0f)}));
    effects.push_back(single(kPostPalette, "postfx_stylize", paletteParams()));
    effects.push_back(single(kPostChromatic, "postfx_color", {floatParam("amount", 4.0f)}));
    effects.push_back(single(kPostCrt, "postfx_stylize",
                             {floatParam("curvature", 0.1f), floatParam("scanlines", 0.3f), floatParam("scanlineSize", 3.0f)}));
    effects.push_back(single(kPostVignette, "postfx_color",
                             {floatParam("intensity", 0.4f), floatParam("inner", 0.3f), floatParam("outer", 0.85f),
                              colorParam("color", black)}));
    effects.push_back(single(kPostGrain, "postfx_color", {floatParam("intensity", 0.05f), floatParam("size", 1.5f)}));
    for (PostEffect_t& effect : effects) {
        addEffect(std::move(effect), EPostPlace::kAfter, {});
    }
}

void CPostFx::addEffect(PostEffect_t effect, EPostPlace place, std::string_view relativeTo) {
    uint32_t uniforms = 0;
    uint32_t textures = 0;
    for (const PostParamDesc_t& param : effect.params) {
        effect.slots.push_back(param.type == EPostParamType::kTexture ? textures++ : uniforms++);
    }
    effect.uniformCount = uniforms;
    effect.shaders.resize(effect.entries.size());
    for (std::size_t i = 0; i < effect.entries.size(); ++i) {
        if (i == 0 && effect.imagesOnly) {
            continue;
        }
        // A built-in chain has entries without pre-passes.
        const PostPassDesc_t* pass = i > 0 && i <= effect.prePasses.size() ? &effect.prePasses[i - 1] : nullptr;
        const std::vector<uint32_t> images =
            pass != nullptr ? imagesOf(pass->images, i - 1) : imagesOf(effect.images, effect.prePasses.size());
        const std::string& file = pass != nullptr && !pass->shader.empty() ? pass->shader : effect.shaderFile;
        const bool compute = pass != nullptr && pass->compute;
        std::vector<ShaderDefine_t> defines = compute ? std::vector<ShaderDefine_t>{} : fragmentDefines(effect, images);
        if (compute && pass->depth > 1) {
            defines.push_back({.name = "ZIGZAG_POST_TARGET_VOLUME"});
        }
        if (compute || std::ranges::any_of(effect.prePasses, [](const PostPassDesc_t& p) { return p.depth > 1; })) {
            // A file hides what its other entries read: the compiler counts everything that is declared.
            defines.push_back({.name = "POST_ENTRY_" + effect.entries[i]});
        }
        loadShader(effect.shaders[i], file, effect.entries[i], compute ? EShaderKind::kCompute : EShaderKind::kFragment, std::move(defines));
        if (compute) {
            effect.shaders[i].names = imageNames(effect, images);
        }
        effect.shaders[i].setup = pass != nullptr && pass->setup != nullptr;
    }

    const int32_t relative = relativeTo.empty() ? -1 : findEffect(relativeTo);
    const auto index = static_cast<uint32_t>(m_effects.size());
    PostSetting_t setting{.effect = index};
    for (const PostParamDesc_t& param : effect.params) {
        setting.values.push_back(param.defaultValue);
    }
    m_effects.push_back(std::move(effect));

    const std::size_t at = insertPosition(m_defaultOrder, place, relative, [](uint32_t e) { return e; });
    m_defaultOrder.insert(m_defaultOrder.begin() + static_cast<std::ptrdiff_t>(at), index);
    for (PostStack_t& stack : m_stacks) {
        if (stack.alive) {
            const std::size_t position = insertPosition(stack.settings, place, relative, [](const PostSetting_t& s) { return s.effect; });
            stack.settings.insert(stack.settings.begin() + static_cast<std::ptrdiff_t>(position), setting);
            stack.resolved = stack.settings;
        }
    }
}

void CPostFx::defineVars() {
    if (m_vars == nullptr) {
        return;
    }
    m_vars->define({.name = "postfx_enable", .description = "Post processing on (off: the image is copied)", .defaultValue = true});
    m_vars->define({.name = "postfx_quality",
                    .description = "Post processing quality 0..2 (bloom levels, FXAA search, depth of field taps)",
                    .defaultValue = 1,
                    .minimum = 0.0f,
                    .maximum = 2.0f});
    for (const PostEffect_t& effect : m_effects) {
        if (!effect.var.empty()) {
            m_vars->define({.name = effect.var, .description = "Post effect '" + effect.name + "' allowed", .defaultValue = true});
        }
    }
}

void CPostFx::fail(std::string message) {
    if (message != m_error) {  // a failure that repeats every frame is logged once
        ZIGZAG_LOG_WARN("postfx", "{}", message);
        m_error = std::move(message);
    }
}

// --- lookups ----------------------------------------------------------------

PostStack_t* CPostFx::findStack(PostStackId_t stack) {
    if (!stack.valid() || stack.index >= m_stacks.size()) {
        return nullptr;
    }
    PostStack_t& found = m_stacks[stack.index];
    return found.alive && found.generation == stack.generation ? &found : nullptr;
}

const PostStack_t* CPostFx::findStack(PostStackId_t stack) const {
    return const_cast<CPostFx*>(this)->findStack(stack);
}

PostVolume_t* CPostFx::findVolume(PostVolumeId_t volume) {
    if (!volume.valid() || volume.index >= m_volumes.size()) {
        return nullptr;
    }
    PostVolume_t& found = m_volumes[volume.index];
    return found.alive && found.generation == volume.generation ? &found : nullptr;
}

int32_t CPostFx::findEffect(std::string_view name) const {
    for (std::size_t i = 0; i < m_effects.size(); ++i) {
        if (m_effects[i].name == name) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

int32_t CPostFx::findParam(uint32_t effect, std::string_view name) const {
    const std::vector<PostParamDesc_t>& params = m_effects[effect].params;
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (params[i].name == name) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

// --- stacks -----------------------------------------------------------------

PostStackId_t CPostFx::createStack() {
    auto slot = std::ranges::find(m_stacks, false, &PostStack_t::alive);
    if (slot == m_stacks.end()) {
        m_stacks.emplace_back();
        slot = m_stacks.end() - 1;
    }
    PostStack_t& stack = *slot;
    stack.alive = true;
    ++stack.generation;
    stack.settings.clear();
    for (const uint32_t effect : m_defaultOrder) {
        PostSetting_t setting{.effect = effect};
        for (const PostParamDesc_t& param : m_effects[effect].params) {
            setting.values.push_back(param.defaultValue);
        }
        stack.settings.push_back(std::move(setting));
    }
    stack.resolved = stack.settings;
    return {.index = static_cast<uint32_t>(slot - m_stacks.begin()), .generation = stack.generation};
}

void CPostFx::destroyStack(PostStackId_t stack) {
    PostStack_t* found = findStack(stack);
    if (found == nullptr) {
        return;
    }
    found->alive = false;
    found->settings.clear();
    found->resolved.clear();
    dropKept([&](const PostKept_t& kept) { return kept.stack == stack; });
    for (PostVolume_t& volume : m_volumes) {
        if (volume.alive && volume.stack == stack) {
            volume.alive = false;
            volume.overrides.clear();
        }
    }
}

bool CPostFx::setEnabled(PostStackId_t stack, std::string_view effect, bool enabled) {
    PostStack_t* found = findStack(stack);
    const int32_t index = findEffect(effect);
    if (found == nullptr || index < 0) {
        return false;
    }
    settingOf(found->settings, static_cast<uint32_t>(index))->enabled = enabled;
    return true;
}

bool CPostFx::setValue(PostStackId_t stack, std::string_view effect, std::string_view name, const PostValue_t& value,
                       EPostParamType type) {
    PostStack_t* found = findStack(stack);
    const int32_t index = findEffect(effect);
    if (found == nullptr || index < 0) {
        return false;
    }
    const int32_t param = findParam(static_cast<uint32_t>(index), name);
    if (param < 0 || m_effects[index].params[param].type != type) {
        return false;
    }
    settingOf(found->settings, static_cast<uint32_t>(index))->values[param] = value;
    return true;
}

bool CPostFx::setFloat(PostStackId_t stack, std::string_view effect, std::string_view name, float value) {
    return setValue(stack, effect, name, value, EPostParamType::kFloat);
}

bool CPostFx::setInt(PostStackId_t stack, std::string_view effect, std::string_view name, int value) {
    return setValue(stack, effect, name, value, EPostParamType::kInt);
}

bool CPostFx::setVec(PostStackId_t stack, std::string_view effect, std::string_view name, const glm::vec4& value) {
    return setValue(stack, effect, name, value, EPostParamType::kVec4);
}

bool CPostFx::setColor(PostStackId_t stack, std::string_view effect, std::string_view name, const glm::vec4& value) {
    return setValue(stack, effect, name, value, EPostParamType::kColor);
}

bool CPostFx::setTexture(PostStackId_t stack, std::string_view effect, std::string_view name, GpuTextureHandle_t value) {
    return setValue(stack, effect, name, value, EPostParamType::kTexture);
}

bool CPostFx::setOrder(PostStackId_t stack, std::span<const std::string> effects) {
    PostStack_t* found = findStack(stack);
    if (found == nullptr) {
        return false;
    }
    std::vector<PostSetting_t> ordered;
    std::vector<PostSetting_t> rest = found->settings;
    for (const std::string& name : effects) {
        const int32_t index = findEffect(name);
        auto it = index < 0 ? rest.end() : std::ranges::find(rest, static_cast<uint32_t>(index), &PostSetting_t::effect);
        if (it == rest.end()) {
            return false;  // unknown or repeated
        }
        ordered.push_back(std::move(*it));
        rest.erase(it);
    }
    std::ranges::move(rest, std::back_inserter(ordered));
    found->settings = std::move(ordered);
    found->resolved = found->settings;
    return true;
}

std::vector<std::string> CPostFx::order(PostStackId_t stack) const {
    std::vector<std::string> names;
    if (const PostStack_t* found = findStack(stack)) {
        for (const PostSetting_t& setting : found->settings) {
            names.push_back(m_effects[setting.effect].name);
        }
    }
    return names;
}

// --- custom effects ---------------------------------------------------------

// "": the passes of the effect are fine.
std::string CPostFx::passFault(const PostEffectDesc_t& desc) const {
    if (desc.prePasses.size() > kPostMaxPrePasses) {
        return std::format("{} pre-passes, at most {}", desc.prePasses.size(), kPostMaxPrePasses);
    }
    if (hasFlag(desc.needs, EPostNeed::kJitter) && desc.jitterSamples == 0) {
        return "it needs kJitter with 0 jitterSamples";
    }
    for (std::size_t i = 0; i < desc.prePasses.size(); ++i) {
        const PostPassDesc_t& pass = desc.prePasses[i];
        const std::string label = std::format("pre-pass {} ('{}') ", i, pass.entry);
        if (pass.entry.empty() || (pass.shader.empty() && desc.shader.empty())) {
            return label + "has no entry or no shader";
        }
        if (const std::string fault = computeFault(pass, m_graphics); !fault.empty()) {
            return label + fault;
        }
        if (!pass.compute && pass.format != EGpuFormat::kUndefined &&
            (isDepthFormat(pass.format) ||
             (m_graphics != nullptr &&
              !m_graphics->supportsFormat(pass.format, EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled)))) {
            return label + "has a format that this device cannot draw into and sample";
        }
        if (const std::string fault = imagesFault(desc, pass.images, i, pass.compute); !fault.empty()) {
            return label + fault;
        }
    }
    if (!desc.imagesOnly) {
        if (const std::string fault = imagesFault(desc, desc.images, desc.prePasses.size(), false); !fault.empty()) {
            return "its own pass " + fault;
        }
    }
    return namesFault(desc);
}

// "": no effect waits for an image that is made from this effect's own images. In such a circle one read could never be
// served, whatever the order.
std::string CPostFx::cycleFault(const PostEffectDesc_t& desc) const {
    std::vector<std::string_view> names;  // images the new effect needs, directly or through others
    for (const PostReadDesc_t& read : desc.reads) {
        names.push_back(read.image);
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
        for (const PostEffect_t& effect : m_effects) {
            if (!std::ranges::contains(effect.prePasses, names[i], &PostPassDesc_t::publish)) {
                continue;
            }
            for (const PostRead_t& read : effect.reads) {
                if (read.image == kPostLightOcclusion) {
                    continue;  // a chain in run order, not a circle: each takes what the one before it made
                }
                if (std::ranges::contains(desc.prePasses, read.image, &PostPassDesc_t::publish)) {
                    return std::format("a circle: it needs '{}' of '{}', which needs its '{}'", names[i], effect.name, read.image);
                }
                if (!std::ranges::contains(names, std::string_view{read.image})) {
                    names.push_back(read.image);
                }
            }
        }
    }
    return {};
}

bool CPostFx::registerEffect(const PostEffectDesc_t& desc) {
    if (desc.name.empty() || (!desc.imagesOnly && (desc.shader.empty() || desc.entry.empty())) || findEffect(desc.name) >= 0) {
        fail("registerEffect: missing name / shader, or the name '" + desc.name + "' is taken");
        return false;
    }
    if (!desc.relativeTo.empty() && findEffect(desc.relativeTo) < 0) {
        fail("registerEffect '" + desc.name + "': no effect '" + desc.relativeTo + "' to place it by");
        return false;
    }
    uint32_t uniforms = 0;
    uint32_t textures = 0;
    for (std::size_t i = 0; i < desc.parameters.size(); ++i) {
        const PostParamDesc_t& param = desc.parameters[i];
        const bool repeated = std::ranges::any_of(desc.parameters.begin(), desc.parameters.begin() + static_cast<std::ptrdiff_t>(i),
                                                  [&](const PostParamDesc_t& other) { return other.name == param.name; });
        if (param.name.empty() || repeated || param.defaultValue.index() != alternativeOf(param.type)) {
            fail("registerEffect '" + desc.name + "': parameter '" + param.name + "' is unnamed, repeated or of the wrong type");
            return false;
        }
        (param.type == EPostParamType::kTexture ? textures : uniforms) += 1;
    }
    if (uniforms > kPostMaxParams || textures > kPostMaxTextures) {
        fail("registerEffect '" + desc.name + "': too many parameters");
        return false;
    }
    std::string fault = lightFault(desc);
    if (fault.empty()) {
        fault = passFault(desc);
    }
    if (fault.empty()) {
        fault = cycleFault(desc);
    }
    if (!fault.empty()) {
        fail("registerEffect '" + desc.name + "': " + fault);
        return false;
    }

    PostEffect_t effect;
    effect.name = desc.name;
    effect.shaderFile = desc.shader;
    effect.entries = {desc.entry};
    for (const PostPassDesc_t& pass : desc.prePasses) {
        effect.entries.push_back(pass.entry);
    }
    effect.prePasses = desc.prePasses;
    effect.viewMatrices = desc.viewMatrices;
    effect.params = desc.parameters;
    effect.requiresDepth = desc.requiresDepth;
    effect.sunShadow = desc.sunShadow;
    effect.images = desc.images;
    effect.imagesOnly = desc.imagesOnly;
    for (const PostReadDesc_t& read : desc.reads) {
        effect.reads.push_back({.image = read.image, .value = read.fallback, .optional = read.optional});
    }
    for (std::size_t i = 0; i < desc.prePasses.size(); ++i) {
        if (desc.prePasses[i].keep) {
            effect.kept.push_back(static_cast<uint32_t>(i));
        }
    }
    effect.needs = desc.needs;
    effect.jitterSamples = desc.jitterSamples;
    effect.stage = desc.stage;
    if (!createSolids(effect) || !createFallbacks(effect)) {
        return false;
    }
    addEffect(std::move(effect), desc.place, desc.relativeTo);
    return true;
}

// --- volumes ----------------------------------------------------------------

PostVolumeId_t CPostFx::createVolume(PostStackId_t stack, const PostVolumeDesc_t& desc) {
    if (findStack(stack) == nullptr) {
        return {};
    }
    auto slot = std::ranges::find(m_volumes, false, &PostVolume_t::alive);
    if (slot == m_volumes.end()) {
        m_volumes.emplace_back();
        slot = m_volumes.end() - 1;
    }
    PostVolume_t& volume = *slot;
    volume.alive = true;
    ++volume.generation;
    volume.stack = stack;
    volume.serial = ++m_volumeSerial;
    volume.desc = desc;
    volume.overrides.clear();
    return {.index = static_cast<uint32_t>(slot - m_volumes.begin()), .generation = volume.generation};
}

bool CPostFx::setVolume(PostVolumeId_t volume, const PostVolumeDesc_t& desc) {
    PostVolume_t* found = findVolume(volume);
    if (found == nullptr) {
        return false;
    }
    found->desc = desc;
    return true;
}

void CPostFx::destroyVolume(PostVolumeId_t volume) {
    if (PostVolume_t* found = findVolume(volume)) {
        found->alive = false;
        found->overrides.clear();
    }
}

bool CPostFx::overrideEnabled(PostVolumeId_t volume, std::string_view effect, bool enabled) {
    PostVolume_t* found = findVolume(volume);
    const int32_t index = findEffect(effect);
    if (found == nullptr || index < 0) {
        return false;
    }
    std::erase_if(found->overrides, [&](const PostOverride_t& o) { return o.effect == static_cast<uint32_t>(index) && o.param < 0; });
    found->overrides.push_back({.effect = static_cast<uint32_t>(index), .param = -1, .value = enabled ? 1 : 0});
    return true;
}

bool CPostFx::overrideValue(PostVolumeId_t volume, std::string_view effect, std::string_view name, const PostValue_t& value) {
    PostVolume_t* found = findVolume(volume);
    const int32_t index = findEffect(effect);
    if (found == nullptr || index < 0) {
        return false;
    }
    const int32_t param = findParam(static_cast<uint32_t>(index), name);
    if (param < 0 || value.index() != alternativeOf(m_effects[index].params[param].type)) {
        return false;
    }
    std::erase_if(found->overrides, [&](const PostOverride_t& o) { return o.effect == static_cast<uint32_t>(index) && o.param == param; });
    found->overrides.push_back({.effect = static_cast<uint32_t>(index), .param = param, .value = value});
    return true;
}

void CPostFx::resolve(PostStackId_t stack, const glm::vec3& position) {
    PostStack_t* found = findStack(stack);
    if (found == nullptr) {
        return;
    }
    found->resolved = found->settings;

    std::vector<const PostVolume_t*> volumes;
    for (const PostVolume_t& volume : m_volumes) {
        if (volume.alive && volume.stack == stack) {
            volumes.push_back(&volume);
        }
    }
    std::ranges::sort(volumes, [](const PostVolume_t* a, const PostVolume_t* b) {
        return a->desc.priority != b->desc.priority ? a->desc.priority < b->desc.priority : a->serial < b->serial;
    });

    for (const PostVolume_t* volume : volumes) {
        const float weight = volumeWeight(volume->desc, position);
        if (weight <= 0.0f) {
            continue;
        }
        for (const PostOverride_t& override : volume->overrides) {
            PostSetting_t* setting = settingOf(found->resolved, override.effect);
            if (override.param < 0) {
                if (weight >= 0.5f) {
                    setting->enabled = std::get<int>(override.value) != 0;
                }
            } else {
                blendValue(setting->values[override.param], override.value, weight);
            }
        }
    }
}

bool CPostFx::enabled(PostStackId_t stack, std::string_view effect) const {
    const PostStack_t* found = findStack(stack);
    const int32_t index = findEffect(effect);
    if (found == nullptr || index < 0) {
        return false;
    }
    return settingOf(found->resolved, static_cast<uint32_t>(index))->enabled;
}

std::optional<PostValue_t> CPostFx::value(PostStackId_t stack, std::string_view effect, std::string_view name) const {
    const PostStack_t* found = findStack(stack);
    const int32_t index = findEffect(effect);
    if (found == nullptr || index < 0) {
        return std::nullopt;
    }
    const int32_t param = findParam(static_cast<uint32_t>(index), name);
    if (param < 0) {
        return std::nullopt;
    }
    return settingOf(found->resolved, static_cast<uint32_t>(index))->values[param];
}

}  // namespace zigzag
