#include "engine/postfx/system/post_fx.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iterator>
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

// "": the images a pass reads are fine.
std::string imagesFault(const std::vector<uint32_t>& images, std::size_t drawnBefore, std::size_t reads) {
    for (const uint32_t image : images) {
        if (image >= drawnBefore) {
            return std::format("reads the image of pre-pass {}, which is not drawn before it", image);
        }
    }
    const std::size_t count = imageCount(images, drawnBefore);
    if (count > kPostMaxPassImages) {
        return std::format("reads {} pre-pass images, at most {}: list the ones it needs in 'images'", count, kPostMaxPassImages);
    }
    const std::size_t textures = kPostPassImageSlot + count + reads;
    if (count + reads > 0 && textures > kGpuMaxTextureSlots) {
        return std::format("needs {} textures, at most {} ({} fixed, {} pre-pass images, {} reads)", textures, kGpuMaxTextureSlots,
                           kPostPassImageSlot, count, reads);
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
        if (std::ranges::contains(desc.prePasses, read.image, &PostPassDesc_t::publish)) {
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
        // Where the reads are bound differs from pass to pass: postfx_inputs.hlsli takes the numbers from here.
        std::vector<ShaderDefine_t> defines;
        const std::size_t images = pass != nullptr ? imageCount(pass->images, i - 1) : imageCount(effect.images, effect.prePasses.size());
        for (std::size_t read = 0; read < effect.reads.size(); ++read) {
            defines.push_back({.name = "ZIGZAG_POST_READ" + std::to_string(read),
                               .value = std::to_string(kPostPassImageSlot + images + read)});
        }
        loadShader(effect.shaders[i], pass != nullptr && !pass->shader.empty() ? pass->shader : effect.shaderFile, effect.entries[i],
                   EShaderKind::kFragment, std::move(defines));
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
    for (std::size_t i = 0; i < desc.prePasses.size(); ++i) {
        const PostPassDesc_t& pass = desc.prePasses[i];
        const std::string label = std::format("pre-pass {} ('{}') ", i, pass.entry);
        if (pass.entry.empty() || (pass.shader.empty() && desc.shader.empty())) {
            return label + "has no entry or no shader";
        }
        if (pass.format != EGpuFormat::kUndefined &&
            (isDepthFormat(pass.format) ||
             (m_graphics != nullptr &&
              !m_graphics->supportsFormat(pass.format, EGpuTextureUsage::kColorTarget | EGpuTextureUsage::kSampled)))) {
            return label + "has a format that this device cannot draw into and sample";
        }
        if (const std::string fault = imagesFault(pass.images, i, desc.reads.size()); !fault.empty()) {
            return label + fault;
        }
    }
    if (!desc.imagesOnly) {
        if (const std::string fault = imagesFault(desc.images, desc.prePasses.size(), desc.reads.size()); !fault.empty()) {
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
    std::string fault = passFault(desc);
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
        effect.reads.push_back({.image = read.image, .value = read.fallback});
    }
    if (!createFallbacks(effect)) {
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
