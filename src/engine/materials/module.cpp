#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_materials.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/materials/api.hpp"
#include "engine/materials/material_file.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zigzag {
namespace {

constexpr uint32_t kFallbackTemplate = 0;  // flat grey: the material's shader is still compiling
constexpr uint32_t kErrorTemplate = 1;     // magenta: it failed
constexpr uint32_t kInvalidIndex = ~0u;
constexpr float kDefaultRoughness = 0.4472136f;  // 1 / sqrt(5): specular power 48, today's default

constexpr std::array<const char*, kMaterialPassCount> kPassDefines{"ZIGZAG_PASS_COLOR", "ZIGZAG_PASS_DEPTH", "ZIGZAG_PASS_SHADOW"};

using Json = nlohmann::json;
using ParsedFile = std::expected<Json, std::string>;

// --- built-in template descriptions ---

std::array<MaterialShaderDesc_t, kMaterialPassCount> meshPasses(const std::string& shader, const std::string& colorFragment) {
    return {MaterialShaderDesc_t{.shader = shader, .fragmentEntry = colorFragment},
            MaterialShaderDesc_t{.shader = shader, .fragmentEntry = "fragment_depth"},
            MaterialShaderDesc_t{.shader = shader, .fragmentEntry = "fragment_depth"}};
}

MaterialParamDesc_t param(std::string name, EMaterialParamType type, glm::vec4 value) {
    return {.name = std::move(name), .type = type, .defaultValue = value};
}

MaterialParamDesc_t scalar(std::string name, float value) {
    return param(std::move(name), EMaterialParamType::kFloat, glm::vec4{value, 0.0f, 0.0f, 0.0f});
}

MaterialTemplateDesc_t standInDesc(const char* name, const char* fragment) {
    MaterialTemplateDesc_t desc{.name = name, .passes = meshPasses("material_fallback", fragment)};
    desc.state.cull = EGpuCullMode::kNone;
    return desc;
}

MaterialTemplateDesc_t litDesc() {
    MaterialTemplateDesc_t desc{.name = "lit", .passes = meshPasses("material_lit", "fragment_main")};
    desc.parameters = {param("base_color", EMaterialParamType::kColor, glm::vec4{1.0f}),
                       param("emissive", EMaterialParamType::kVec3, glm::vec4{0.0f}),
                       scalar("grid_strength", 0.0f),
                       scalar("metallic", 0.0f),
                       scalar("roughness", kDefaultRoughness),
                       scalar("specular", 0.18f),
                       scalar("occlusion_strength", 1.0f),
                       scalar("normal_scale", 1.0f),
                       scalar("alpha_cutoff", 0.5f)};
    desc.textures = {{.name = "base_color_map", .defaultTexture = EMaterialTextureDefault::kWhite},
                     {.name = "normal_map", .defaultTexture = EMaterialTextureDefault::kFlatNormal},
                     {.name = "metallic_roughness_map", .defaultTexture = EMaterialTextureDefault::kWhite},
                     {.name = "occlusion_map", .defaultTexture = EMaterialTextureDefault::kWhite}};
    desc.state.cull = EGpuCullMode::kNone;  // today's materials are double sided by default
    return desc;
}

MaterialTemplateDesc_t rimDesc() {
    MaterialTemplateDesc_t desc = litDesc();
    desc.name = "rim";
    desc.passes = meshPasses("material_lit", "fragment_rim");
    desc.parameters.push_back(scalar("rim_amount", 0.8f));
    return desc;
}

MaterialTemplateDesc_t unlitDesc() {
    MaterialTemplateDesc_t desc{.name = "unlit", .passes = meshPasses("material_unlit", "fragment_main")};
    desc.parameters = {param("base_color", EMaterialParamType::kColor, glm::vec4{1.0f}),
                       param("emissive", EMaterialParamType::kVec3, glm::vec4{0.0f}), scalar("alpha_cutoff", 0.5f)};
    desc.textures = {{.name = "base_color_map", .defaultTexture = EMaterialTextureDefault::kWhite}};
    desc.state.cull = EGpuCullMode::kNone;
    return desc;
}

MaterialTemplateDesc_t spriteDesc() {
    MaterialTemplateDesc_t desc{.name = "sprite"};
    desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)] = {.shader = "material_sprite"};
    desc.parameters = {param("color", EMaterialParamType::kColor, glm::vec4{1.0f}), scalar("alpha_cutoff", 0.5f)};
    desc.textures = {{.name = "sprite_map", .defaultTexture = EMaterialTextureDefault::kWhite}};
    desc.state = {.blend = EGpuBlend::kAlpha,
                  .depthTest = false,
                  .depthWrite = false,
                  .cull = EGpuCullMode::kNone,
                  .queue = EMaterialQueue::kTransparent,
                  .castShadow = false};
    return desc;
}

MaterialTemplateDesc_t spriteLitDesc() {
    MaterialTemplateDesc_t desc = spriteDesc();
    desc.name = "sprite_lit";
    desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)] = {
        .shader = "material_sprite", .fragmentEntry = "fragment_lit", .defines = {{.name = "ZIGZAG_SPRITE_LIT"}}};
    desc.textures.push_back({.name = "normal_map", .defaultTexture = EMaterialTextureDefault::kFlatNormal});
    return desc;
}

MaterialTemplateDesc_t skyDesc() {
    MaterialTemplateDesc_t desc{.name = "sky"};
    desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)] = {.shader = "material_sky"};
    desc.parameters = {param("tint", EMaterialParamType::kColor, glm::vec4{1.0f})};
    desc.state = {.depthTest = false,
                  .depthWrite = false,
                  .cull = EGpuCullMode::kNone,
                  .queue = EMaterialQueue::kBackground,
                  .castShadow = false};
    return desc;
}

// --- small helpers ---

EShaderTarget targetOf(EGpuShaderFormat format) {
    switch (format) {
        case EGpuShaderFormat::kSpirv: return EShaderTarget::kSpirv;
        case EGpuShaderFormat::kMsl: return EShaderTarget::kMsl;
        case EGpuShaderFormat::kDxil: return EShaderTarget::kDxil;
    }
    return EShaderTarget::kSpirv;
}

bool acceptsVec(EMaterialParamType type) {
    return type == EMaterialParamType::kVec2 || type == EMaterialParamType::kVec3 || type == EMaterialParamType::kVec4;
}

uint32_t byteSize(EMaterialParamType type) {
    switch (type) {
        case EMaterialParamType::kVec2: return 8;
        case EMaterialParamType::kVec3: return 12;
        case EMaterialParamType::kVec4:
        case EMaterialParamType::kColor: return 16;
        default: return 4;
    }
}

// The value as the shader reads it: colours sRGB -> linear, ints and bools as 32-bit integers.
std::array<std::byte, 16> packValue(EMaterialParamType type, const glm::vec4& value) {
    std::array<std::byte, 16> bytes{};
    if (type == EMaterialParamType::kInt) {
        const auto integer = static_cast<int32_t>(value.x);
        std::memcpy(bytes.data(), &integer, sizeof(integer));
    } else if (type == EMaterialParamType::kBool) {
        const uint32_t flag = value.x != 0.0f ? 1u : 0u;
        std::memcpy(bytes.data(), &flag, sizeof(flag));
    } else if (type == EMaterialParamType::kColor) {
        const glm::vec4 linear{std::pow(value.r, 2.2f), std::pow(value.g, 2.2f), std::pow(value.b, 2.2f), value.a};
        std::memcpy(bytes.data(), &linear, sizeof(linear));
    } else {
        std::memcpy(bytes.data(), &value, sizeof(value));
    }
    return bytes;
}

// FNV-1a over the bound handles: the texture-set part of the sort key.
uint32_t hashBindings(const std::vector<MaterialTextureBinding_t>& bindings) {
    uint32_t hash = 2166136261u;
    const auto mix = [&hash](uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            hash = (hash ^ ((value >> shift) & 0xffu)) * 16777619u;
        }
    };
    for (const MaterialTextureBinding_t& binding : bindings) {
        mix(binding.texture.index);
        mix(binding.texture.generation);
        mix(binding.sampler.index);
        mix(binding.sampler.generation);
    }
    return hash;
}

uint64_t sortKey(EMaterialQueue queue, uint32_t entry, uint32_t textures, uint32_t instance) {
    return (static_cast<uint64_t>(queue) << 61) | ((static_cast<uint64_t>(entry) & 0x1fffffu) << 40) |
           ((static_cast<uint64_t>(textures) & 0xfffffu) << 20) | (static_cast<uint64_t>(instance) & 0xfffffu);
}

bool skippedIn(const MaterialTemplateDesc_t& desc, EMaterialPass pass) {
    if (desc.passes[static_cast<std::size_t>(pass)].shader.empty()) {
        return true;
    }
    if (pass == EMaterialPass::kColor) {
        return false;
    }
    const EMaterialQueue queue = desc.state.queue;
    const bool solid = queue == EMaterialQueue::kOpaque || queue == EMaterialQueue::kAlphaTest;
    return !solid || (pass == EMaterialPass::kShadow && !desc.state.castShadow);
}

std::optional<std::string> validate(const MaterialTemplateDesc_t& desc) {
    if (desc.name.empty()) {
        return "a template needs a name";
    }
    if (desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)].shader.empty()) {
        return desc.name + ": no colour pass shader";
    }
    if (desc.parameters.size() > kMaterialMaxParameters || desc.textures.size() > kMaterialMaxTextures) {
        return desc.name + ": too many parameters or textures";
    }
    std::set<std::string> names;
    for (const MaterialParamDesc_t& p : desc.parameters) {
        if (p.name.empty() || !names.insert(p.name).second) {
            return desc.name + ": empty or repeated parameter name " + p.name;
        }
    }
    for (const MaterialTextureDesc_t& t : desc.textures) {
        if (t.name.empty() || !names.insert(t.name).second) {
            return desc.name + ": empty or repeated texture name " + t.name;
        }
    }
    return std::nullopt;
}

// --- state ---

struct Template_t {
    uint32_t generation = 0;
    MaterialTemplateDesc_t desc;
    std::string file;
    EMaterialTemplateState state = EMaterialTemplateState::kReady;
    uint32_t revision = 0;
    std::string error;        // the material file's
    std::string shaderError;  // the last failed pipeline of this template
    WatchId_t watch = 0;
    uint32_t loadTicket = 0;  // the newest load; older results are dropped
};

struct Pass_t {
    uint32_t generation = 0;
    MaterialPassDesc_t desc;
};

struct UserTexture_t {
    GpuTextureHandle_t texture;
    GpuSamplerHandle_t sampler;
};

// One (template, pass, variant): its shaders, its pipeline and the layout of its parameter block.
struct Entry_t {
    bool alive = true;
    uint32_t templateIndex = 0;
    uint32_t passIndex = 0;
    EMaterialVariant variant = EMaterialVariant::kNone;
    std::string name;
    ShaderId_t vertex = 0;
    ShaderId_t fragment = 0;
    uint32_t vertexVersion = 0;
    uint32_t fragmentVersion = 0;
    EMaterialStatus status = EMaterialStatus::kFallback;
    std::string error;
    bool dirty = true;  // look at the shaders again (set at creation and by IShaders::onChanged)
    GpuPipelineHandle_t pipeline;
    uint32_t revision = 0;  // changes whenever pipeline or layout change
    uint32_t blockSize = 0;
    std::vector<int32_t> offsets;  // per template parameter, -1: not in the block
    std::vector<uint32_t> sizes;
    uint32_t samplerCount = 0;  // fragment
};

// What prepare() hands out for one instance in one entry.
struct Prepared_t {
    uint32_t entryRevision = 0;
    uint32_t instanceRevision = 0;
    std::vector<std::byte> block;
    std::vector<MaterialTextureBinding_t> bindings;
    uint32_t textureHash = 0;
};

struct Instance_t {
    uint32_t generation = 0;
    bool alive = false;
    uint32_t templateIndex = 0;
    std::vector<std::optional<glm::vec4>> values;  // per template parameter; empty: the default
    std::vector<UserTexture_t> textures;           // per template texture; invalid: the default
    uint32_t revision = 1;
    std::vector<std::pair<uint32_t, std::unique_ptr<Prepared_t>>> prepared;  // by entry index
};

struct GpuShader_t {
    uint32_t version = 0;
    GpuShaderHandle_t handle;
};

class CMaterials final : public IMaterials {
public:
    ~CMaterials() override = default;

    // ------------------------------------------------------------------ lifecycle
    bool initialize(const MaterialsDesc_t& desc) override {
        shutdown();
        ++m_epoch;
        if (desc.graphics == nullptr || desc.shaders == nullptr) {
            return fail("initialize: graphics and shaders are required");
        }
        m_desc = desc;
        m_graphics = desc.graphics;
        m_shaders = desc.shaders;
        m_format = m_graphics->capabilities().shaderFormat;
        m_target = targetOf(m_format);
        defineVars();
        if (!createDefaults()) {
            const std::string reason = m_lastError;
            shutdown();
            return fail(reason);
        }
        m_shaders->onChanged(&CMaterials::onShaderChanged, this);
        createBuiltIns();
        warmStandIns();
        m_lastError.clear();
        return true;
    }

    void shutdown() override {
        if (m_graphics == nullptr) {
            return;
        }
        m_shaders->removeOnChanged(&CMaterials::onShaderChanged, this);
        for (Entry_t& entry : m_entries) {
            m_graphics->destroy(entry.pipeline);
        }
        for (auto& [id, shader] : m_gpuShaders) {
            m_graphics->destroy(shader.handle);
        }
        for (GpuTextureHandle_t texture : m_defaultTextures) {
            m_graphics->destroy(texture);
        }
        m_graphics->destroy(m_sampler);
        if (IFiles* fileSystem = files::get()) {
            for (const Template_t& t : m_templates) {
                if (t.watch != 0) {
                    fileSystem->unwatch(t.watch);
                }
            }
        }
        m_templates.clear();
        m_templateNames.clear();
        m_files.clear();
        m_passes.clear();
        m_instances.clear();
        m_freeInstances.clear();
        m_entries.clear();
        m_entryIndex.clear();
        m_gpuShaders.clear();
        m_requested.clear();
        m_defaultTextures = {};
        m_sampler = {};
        m_fileReloads = 0;
        m_graphics = nullptr;
        m_shaders = nullptr;
        ++m_epoch;  // loads still running are dropped
    }

    const char* lastError() const override { return m_lastError.c_str(); }

    void pump() override {
        // An entry nobody prepares any more (a variant drawn once) must still leave "compiling" when its shaders
        // arrive, or stats().compiling would never reach zero.
        for (Entry_t& entry : m_entries) {
            if (entry.alive && entry.status != EMaterialStatus::kSkipped) {
                resolve(entry);
            }
        }
        IFiles* fileSystem = files::get();
        if (fileSystem == nullptr) {
            return;
        }
        const bool hotReload = m_desc.vars == nullptr || m_desc.vars->getBool("mat_hot_reload");
        for (uint32_t index = 0; index < m_templates.size(); ++index) {
            if (m_templates[index].watch == 0) {
                continue;
            }
            bool changed = false;
            while (fileSystem->nextChange(m_templates[index].watch)) {
                changed = true;
            }
            if (changed && hotReload) {
                ZIGZAG_LOG_INFO("materials", "reloading {}", m_templates[index].file);
                startLoad(index);
            }
        }
    }

    // ------------------------------------------------------------------ templates
    MaterialTemplateId_t createTemplate(const MaterialTemplateDesc_t& desc) override {
        if (m_graphics == nullptr) {
            return {};
        }
        if (std::optional<std::string> error = validate(desc)) {
            fail("createTemplate: " + *error);
            return {};
        }
        if (m_templateNames.contains(desc.name)) {
            fail("createTemplate: the name is in use: " + desc.name);
            return {};
        }
        const auto index = static_cast<uint32_t>(m_templates.size());
        m_templates.push_back({.generation = nextGeneration()});
        setDesc(index, desc);
        return {.index = index, .generation = m_templates[index].generation};
    }

    MaterialTemplateId_t loadTemplate(std::string_view file) override {
        if (m_graphics == nullptr || !files::isSafePath(file)) {
            return {};
        }
        if (const auto found = m_files.find(std::string{file}); found != m_files.end()) {
            return {.index = found->second, .generation = m_templates[found->second].generation};
        }
        const auto index = static_cast<uint32_t>(m_templates.size());
        Template_t& t = m_templates.emplace_back();
        t.generation = nextGeneration();
        t.file = std::string{file};
        t.state = EMaterialTemplateState::kLoading;
        if (IFiles* fileSystem = files::get()) {
            t.watch = fileSystem->watch(file);
        }
        m_files.emplace(t.file, index);
        startLoad(index);
        return {.index = index, .generation = t.generation};
    }

    MaterialTemplateId_t findTemplate(std::string_view name) const override {
        const auto found = m_templateNames.find(std::string{name});
        if (found == m_templateNames.end()) {
            return {};
        }
        return {.index = found->second, .generation = m_templates[found->second].generation};
    }

    MaterialTemplateInfo_t templateInfo(MaterialTemplateId_t id) const override {
        const Template_t* t = findTemplateSlot(id);
        if (t == nullptr) {
            return {.error = "invalid template id"};
        }
        return {.name = t->desc.name, .file = t->file, .state = t->state, .revision = t->revision,
                .error = t->error.empty() ? t->shaderError : t->error, .desc = t->desc};
    }

    // ------------------------------------------------------------------ passes
    MaterialPassId_t registerPass(const MaterialPassDesc_t& desc) override {
        if (m_graphics == nullptr) {
            return {};
        }
        m_passes.push_back({.generation = nextGeneration(), .desc = desc});
        return {.index = static_cast<uint32_t>(m_passes.size() - 1), .generation = m_passes.back().generation};
    }

    // ------------------------------------------------------------------ instances
    MaterialId_t create(MaterialTemplateId_t templateId) override {
        if (findTemplateSlot(templateId) == nullptr) {
            return {};
        }
        uint32_t index = 0;
        if (!m_freeInstances.empty()) {
            index = m_freeInstances.back();
            m_freeInstances.pop_back();
        } else {
            index = static_cast<uint32_t>(m_instances.size());
            m_instances.emplace_back();
        }
        Instance_t& instance = m_instances[index];
        const Template_t& t = m_templates[templateId.index];
        instance = Instance_t{};
        instance.generation = nextGeneration();
        instance.alive = true;
        instance.templateIndex = templateId.index;
        instance.values.resize(t.desc.parameters.size());
        instance.textures.resize(t.desc.textures.size());
        return {.index = index, .generation = instance.generation};
    }

    void destroy(MaterialId_t material) override {
        if (Instance_t* instance = findInstance(material)) {
            *instance = Instance_t{};
            m_freeInstances.push_back(material.index);
        }
    }

    bool alive(MaterialId_t material) const override { return findInstance(material) != nullptr; }

    MaterialTemplateId_t templateOf(MaterialId_t material) const override {
        const Instance_t* instance = findInstance(material);
        if (instance == nullptr) {
            return {};
        }
        return {.index = instance->templateIndex, .generation = m_templates[instance->templateIndex].generation};
    }

    bool setFloat(MaterialId_t material, std::string_view name, float value) override {
        return setValue(material, name, glm::vec4{value, 0.0f, 0.0f, 0.0f},
                        [](EMaterialParamType type) { return type == EMaterialParamType::kFloat; });
    }

    bool setVec(MaterialId_t material, std::string_view name, const glm::vec4& value) override {
        return setValue(material, name, value, acceptsVec);
    }

    bool setColor(MaterialId_t material, std::string_view name, const glm::vec4& srgb) override {
        return setValue(material, name, srgb, [](EMaterialParamType type) { return type == EMaterialParamType::kColor; });
    }

    bool setInt(MaterialId_t material, std::string_view name, int32_t value) override {
        return setValue(material, name, glm::vec4{static_cast<float>(value), 0.0f, 0.0f, 0.0f},
                        [](EMaterialParamType type) { return type == EMaterialParamType::kInt; });
    }

    bool setBool(MaterialId_t material, std::string_view name, bool value) override {
        return setValue(material, name, glm::vec4{value ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f},
                        [](EMaterialParamType type) { return type == EMaterialParamType::kBool; });
    }

    bool reset(MaterialId_t material, std::string_view name) override {
        Instance_t* instance = findInstance(material);
        const uint32_t index = instance != nullptr ? parameterIndex(instance->templateIndex, name) : kInvalidIndex;
        if (index == kInvalidIndex) {
            return false;
        }
        instance->values[index].reset();
        ++instance->revision;
        return true;
    }

    bool setTexture(MaterialId_t material, std::string_view name, GpuTextureHandle_t texture, GpuSamplerHandle_t sampler) override {
        Instance_t* instance = findInstance(material);
        if (instance == nullptr) {
            return false;
        }
        const std::vector<MaterialTextureDesc_t>& textures = m_templates[instance->templateIndex].desc.textures;
        const auto found = std::ranges::find(textures, name, &MaterialTextureDesc_t::name);
        if (found == textures.end()) {
            return false;
        }
        instance->textures[static_cast<std::size_t>(found - textures.begin())] = {.texture = texture, .sampler = sampler};
        ++instance->revision;
        return true;
    }

    std::string lastError(MaterialId_t material) const override {
        const Instance_t* instance = findInstance(material);
        if (instance == nullptr) {
            return "invalid material id";
        }
        const Template_t& t = m_templates[instance->templateIndex];
        return t.error.empty() ? t.shaderError : t.error;
    }

    // ------------------------------------------------------------------ prepare
    void prepare(std::span<const MaterialId_t> materials, MaterialPassId_t pass, EMaterialVariant variant,
                 std::span<PreparedMaterial_t> out) override {
        const bool passOk = findPass(pass) != nullptr;
        const std::size_t count = std::min(materials.size(), out.size());
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = PreparedMaterial_t{};
            if (passOk) {
                prepareOne(materials[i], pass.index, variant, out[i]);
            }
        }
    }

    GpuPipelineDesc_t describe(MaterialId_t material, MaterialPassId_t pass, EMaterialVariant variant) const override {
        const Instance_t* instance = findInstance(material);
        const Pass_t* p = findPass(pass);
        if (instance == nullptr || p == nullptr) {
            return {};
        }
        GpuPipelineDesc_t desc = pipelineDesc(m_templates[instance->templateIndex].desc, p->desc);
        const auto found = m_entryIndex.find({instance->templateIndex, pass.index, static_cast<uint8_t>(variant)});
        if (found != m_entryIndex.end()) {
            const Entry_t& entry = m_entries[found->second];
            desc.vertexShader = gpuShaderHandle(entry.vertex);
            desc.fragmentShader = gpuShaderHandle(entry.fragment);
        }
        return desc;
    }

    MaterialsStats_t stats() const override {
        MaterialsStats_t stats;
        stats.templates = static_cast<uint32_t>(m_templates.size());
        stats.instances = static_cast<uint32_t>(std::ranges::count_if(m_instances, &Instance_t::alive));
        stats.passes = static_cast<uint32_t>(m_passes.size());
        stats.variants = static_cast<uint32_t>(m_requested.size());
        stats.fileReloads = m_fileReloads;
        for (const Entry_t& entry : m_entries) {
            if (!entry.alive) {
                continue;
            }
            ++stats.pipelines;
            stats.compiling += entry.status == EMaterialStatus::kFallback ? 1u : 0u;
            stats.failed += entry.status == EMaterialStatus::kError ? 1u : 0u;
        }
        return stats;
    }

private:
    bool fail(std::string message) {
        m_lastError = std::move(message);
        ZIGZAG_LOG_WARN("materials", "{}", m_lastError);
        return false;
    }

    uint32_t nextGeneration() { return m_nextGeneration++; }

    // ------------------------------------------------------------------ setup
    void defineVars() {
        if (m_desc.vars == nullptr) {
            return;
        }
        std::ignore = m_desc.vars->define(
            {.name = "mat_hot_reload", .description = "Reload changed material files", .defaultValue = true});
        std::ignore = m_desc.vars->define({.name = "mat_anisotropy",
                                           .description = "Anisotropic filtering of material textures (read at initialize)",
                                           .defaultValue = 8.0f,
                                           .minimum = 1.0f,
                                           .maximum = 16.0f});
    }

    bool createDefaults() {
        const float anisotropy = m_desc.vars != nullptr ? m_desc.vars->getFloat("mat_anisotropy") : 8.0f;
        m_sampler = m_graphics->createSampler({.addressU = EGpuAddressMode::kRepeat,
                                               .addressV = EGpuAddressMode::kRepeat,
                                               .addressW = EGpuAddressMode::kRepeat,
                                               .maxAnisotropy = anisotropy,
                                               .debugName = "material"});
        constexpr std::array<std::array<uint8_t, 4>, 3> kPixels{{{255, 255, 255, 255}, {0, 0, 0, 255}, {128, 128, 255, 255}}};
        constexpr std::array<const char*, 3> kNames{"material white", "material black", "material flat normal"};
        for (std::size_t i = 0; i < kPixels.size(); ++i) {
            m_defaultTextures[i] = m_graphics->createTexture(
                {.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm, .usage = EGpuTextureUsage::kSampled, .debugName = kNames[i]},
                std::as_bytes(std::span{kPixels[i]}));
        }
        const bool ok = m_sampler.valid() && std::ranges::all_of(m_defaultTextures, &GpuTextureHandle_t::valid);
        return ok || fail(std::string{"default textures / sampler: "} + m_graphics->lastError());
    }

    void createBuiltIns() {
        for (const MaterialTemplateDesc_t& desc : {standInDesc("zigzag_fallback", "fragment_fallback"), standInDesc("zigzag_error", "fragment_error"),
                                                   litDesc(), rimDesc(), unlitDesc(), spriteDesc(), spriteLitDesc(), skyDesc()}) {
            std::ignore = createTemplate(desc);
        }
    }

    // The stand-ins' plain colour shaders are asked for now, so they are ready before the first material needs them.
    void warmStandIns() {
        for (const uint32_t index : {kFallbackTemplate, kErrorTemplate}) {
            std::ignore = requestShader(index, EMaterialPass::kColor, EMaterialVariant::kNone, true, false);
            std::ignore = requestShader(index, EMaterialPass::kColor, EMaterialVariant::kNone, false, false);
        }
    }

    // ------------------------------------------------------------------ lookups
    const Template_t* findTemplateSlot(MaterialTemplateId_t id) const {
        return id.index < m_templates.size() && id.generation != 0 && m_templates[id.index].generation == id.generation
                   ? &m_templates[id.index]
                   : nullptr;
    }

    const Pass_t* findPass(MaterialPassId_t id) const {
        return id.index < m_passes.size() && id.generation != 0 && m_passes[id.index].generation == id.generation ? &m_passes[id.index]
                                                                                                                  : nullptr;
    }

    Instance_t* findInstance(MaterialId_t id) {
        return id.index < m_instances.size() && id.generation != 0 && m_instances[id.index].alive &&
                       m_instances[id.index].generation == id.generation
                   ? &m_instances[id.index]
                   : nullptr;
    }

    const Instance_t* findInstance(MaterialId_t id) const { return const_cast<CMaterials*>(this)->findInstance(id); }

    uint32_t parameterIndex(uint32_t templateIndex, std::string_view name) const {
        const std::vector<MaterialParamDesc_t>& params = m_templates[templateIndex].desc.parameters;
        const auto found = std::ranges::find(params, name, &MaterialParamDesc_t::name);
        return found == params.end() ? kInvalidIndex : static_cast<uint32_t>(found - params.begin());
    }

    template <typename Accepts>
    bool setValue(MaterialId_t material, std::string_view name, const glm::vec4& value, Accepts accepts) {
        Instance_t* instance = findInstance(material);
        const uint32_t index = instance != nullptr ? parameterIndex(instance->templateIndex, name) : kInvalidIndex;
        if (index == kInvalidIndex || !accepts(m_templates[instance->templateIndex].desc.parameters[index].type)) {
            return false;
        }
        instance->values[index] = value;
        ++instance->revision;
        return true;
    }

    // ------------------------------------------------------------------ template descriptions
    // A new description for a template: its pipelines go, its instances keep their values by name.
    void setDesc(uint32_t index, const MaterialTemplateDesc_t& desc) {
        Template_t& t = m_templates[index];
        destroyEntries(index);
        for (Instance_t& instance : m_instances) {
            if (instance.alive && instance.templateIndex == index) {
                remap(instance, t.desc, desc);
            }
        }
        if (const auto found = m_templateNames.find(t.desc.name); found != m_templateNames.end() && found->second == index) {
            m_templateNames.erase(found);
        }
        t.desc = desc;
        m_templateNames[desc.name] = index;
        ++t.revision;
        t.shaderError.clear();
    }

    static void remap(Instance_t& instance, const MaterialTemplateDesc_t& from, const MaterialTemplateDesc_t& to) {
        std::vector<std::optional<glm::vec4>> values(to.parameters.size());
        for (std::size_t i = 0; i < to.parameters.size(); ++i) {
            const auto old = std::ranges::find(from.parameters, to.parameters[i].name, &MaterialParamDesc_t::name);
            const auto oldIndex = static_cast<std::size_t>(old - from.parameters.begin());
            if (old != from.parameters.end() && old->type == to.parameters[i].type && oldIndex < instance.values.size()) {
                values[i] = instance.values[oldIndex];
            }
        }
        std::vector<UserTexture_t> textures(to.textures.size());
        for (std::size_t i = 0; i < to.textures.size(); ++i) {
            const auto old = std::ranges::find(from.textures, to.textures[i].name, &MaterialTextureDesc_t::name);
            const auto oldIndex = static_cast<std::size_t>(old - from.textures.begin());
            if (old != from.textures.end() && oldIndex < instance.textures.size()) {
                textures[i] = instance.textures[oldIndex];
            }
        }
        instance.values = std::move(values);
        instance.textures = std::move(textures);
        instance.prepared.clear();
        ++instance.revision;
    }

    void destroyEntries(uint32_t templateIndex) {
        for (uint32_t i = 0; i < m_entries.size(); ++i) {
            Entry_t& entry = m_entries[i];
            if (entry.alive && entry.templateIndex == templateIndex) {
                m_graphics->destroy(entry.pipeline);
                entry = Entry_t{.alive = false};
                std::erase_if(m_entryIndex, [i](const auto& item) { return item.second == i; });
            }
        }
    }

    // ------------------------------------------------------------------ material files
    void startLoad(uint32_t index) {
        Template_t& t = m_templates[index];
        const uint32_t ticket = ++t.loadTicket;
        const uint32_t epoch = m_epoch;
        auto result = std::make_shared<ParsedFile>(std::unexpected(std::string{"not read"}));
        threading::runThen(
            [file = t.file, result] {
                TextResult_t text = files::readText(file);
                *result = text ? material_file::parse(*text) : ParsedFile{std::unexpected(text.error())};
            },
            [this, index, ticket, epoch, result] {
                if (epoch == m_epoch && index < m_templates.size() && m_templates[index].loadTicket == ticket) {
                    applyFile(index, *result);
                }
            });
    }

    std::expected<MaterialTemplateDesc_t, std::string> descFromFile(uint32_t index, const ParsedFile& parsed) const {
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        const std::string base = material_file::baseName(*parsed);
        const auto found = m_templateNames.find(base);
        const bool baseOk = !base.empty() && found != m_templateNames.end() && found->second != index;
        std::expected<MaterialTemplateDesc_t, std::string> desc =
            material_file::toDesc(*parsed, m_templates[index].file, baseOk ? &m_templates[found->second].desc : nullptr);
        if (!desc) {
            return desc;
        }
        if (std::optional<std::string> error = validate(*desc)) {
            return std::unexpected(*error);
        }
        const auto owner = m_templateNames.find(desc->name);
        if (owner != m_templateNames.end() && owner->second != index) {
            return std::unexpected("the name is in use: " + desc->name);
        }
        return desc;
    }

    void applyFile(uint32_t index, const ParsedFile& parsed) {
        std::expected<MaterialTemplateDesc_t, std::string> desc = descFromFile(index, parsed);
        Template_t& t = m_templates[index];
        if (!desc) {
            t.error = t.file + ": " + desc.error();
            ZIGZAG_LOG_WARN("materials", "{}", t.error);
            if (t.state != EMaterialTemplateState::kReady) {
                t.state = EMaterialTemplateState::kFailed;  // a failed reload keeps the last good description
                ++t.revision;
            }
            return;
        }
        if (t.state == EMaterialTemplateState::kReady) {
            ++m_fileReloads;
        }
        setDesc(index, *desc);
        m_templates[index].state = EMaterialTemplateState::kReady;
        m_templates[index].error.clear();
    }

    // ------------------------------------------------------------------ shaders and pipelines
    ShaderId_t requestShader(uint32_t templateIndex, EMaterialPass pass, EMaterialVariant variant, bool vertex, bool noVertexInput) {
        const MaterialTemplateDesc_t& desc = m_templates[templateIndex].desc;
        const MaterialShaderDesc_t& shader = desc.passes[static_cast<std::size_t>(pass)];
        const bool standIn = templateIndex == kFallbackTemplate || templateIndex == kErrorTemplate;
        ShaderOptions_t options{.kind = vertex ? EShaderKind::kVertex : EShaderKind::kFragment,
                                .entry = vertex ? shader.vertexEntry : shader.fragmentEntry,
                                .defines = m_desc.defines};
        if (vertex && standIn && noVertexInput) {
            options.entry = "vertex_fullscreen";
        }
        options.defines.push_back({.name = kPassDefines[static_cast<std::size_t>(pass)]});
        if (hasFlag(variant, EMaterialVariant::kSkinned)) {
            options.defines.push_back({.name = "ZIGZAG_SKINNED"});
        }
        if (hasFlag(variant, EMaterialVariant::kInstanced)) {
            options.defines.push_back({.name = "ZIGZAG_INSTANCED"});
        }
        if (desc.state.queue == EMaterialQueue::kAlphaTest) {
            options.defines.push_back({.name = "ZIGZAG_ALPHA_TEST"});
        }
        options.defines.insert(options.defines.end(), shader.defines.begin(), shader.defines.end());
        const ShaderId_t id = m_shaders->load(shader.shader, options);
        if (id != 0) {
            m_requested.insert(id);
        }
        return id;
    }

    uint32_t entryFor(uint32_t templateIndex, uint32_t passIndex, EMaterialVariant variant) {
        const std::tuple key{templateIndex, passIndex, static_cast<uint8_t>(variant)};
        if (const auto found = m_entryIndex.find(key); found != m_entryIndex.end()) {
            return found->second;
        }
        const Template_t& t = m_templates[templateIndex];
        const MaterialPassDesc_t& pass = m_passes[passIndex].desc;
        Entry_t entry{.templateIndex = templateIndex, .passIndex = passIndex, .variant = variant};
        entry.name = t.desc.name + "/" + pass.name;
        entry.revision = m_nextRevision++;
        if (skippedIn(t.desc, pass.kind)) {
            entry.status = EMaterialStatus::kSkipped;
            entry.dirty = false;
        } else {
            const bool noInput = pass.vertexLayout.attributeCount == 0;
            entry.vertex = requestShader(templateIndex, pass.kind, variant, true, noInput);
            entry.fragment = requestShader(templateIndex, pass.kind, variant, false, noInput);
        }
        const auto index = static_cast<uint32_t>(m_entries.size());
        m_entries.push_back(std::move(entry));
        m_entryIndex.emplace(key, index);
        return index;
    }

    static void onShaderChanged(ShaderId_t id, void* user) {
        for (Entry_t& entry : static_cast<CMaterials*>(user)->m_entries) {
            if (entry.alive && (entry.vertex == id || entry.fragment == id)) {
                entry.dirty = true;
            }
        }
    }

    void markFailed(Entry_t& entry, std::string error) {
        m_graphics->destroy(entry.pipeline);
        entry.pipeline = {};
        entry.status = EMaterialStatus::kError;
        entry.error = entry.name + ": " + error;
        entry.revision = m_nextRevision++;
        m_templates[entry.templateIndex].shaderError = entry.error;
        ZIGZAG_LOG_WARN("materials", "{}", entry.error);
    }

    // Looks at the shaders of a dirty entry: compiling, failed, or ready (then the pipeline is (re)built).
    void resolve(Entry_t& entry) {
        if (!entry.dirty) {
            return;
        }
        entry.dirty = false;
        const ShaderState_t vertex = m_shaders->state(entry.vertex);
        const ShaderState_t fragment = m_shaders->state(entry.fragment);
        if (vertex.state == EShaderState::kFailed || fragment.state == EShaderState::kFailed) {
            markFailed(entry, vertex.state == EShaderState::kFailed ? vertex.error : fragment.error);
            return;
        }
        if (vertex.state == EShaderState::kCompiling || fragment.state == EShaderState::kCompiling) {
            entry.status = entry.pipeline.valid() ? entry.status : EMaterialStatus::kFallback;
            return;
        }
        if (entry.pipeline.valid() && entry.vertexVersion == vertex.version && entry.fragmentVersion == fragment.version) {
            return;
        }
        build(entry, vertex.version, fragment.version);
    }

    void build(Entry_t& entry, uint32_t vertexVersion, uint32_t fragmentVersion) {
        const GpuShaderHandle_t vertex = gpuShader(entry.vertex, vertexVersion, EShaderStage::kVertex);
        const GpuShaderHandle_t fragment = gpuShader(entry.fragment, fragmentVersion, EShaderStage::kFragment);
        if (!vertex.valid() || !fragment.valid()) {
            markFailed(entry, std::string{"shader object: "} + m_graphics->lastError());
            return;
        }
        GpuPipelineDesc_t desc = pipelineDesc(m_templates[entry.templateIndex].desc, m_passes[entry.passIndex].desc);
        desc.vertexShader = vertex;
        desc.fragmentShader = fragment;
        desc.debugName = entry.name.c_str();
        const GpuPipelineHandle_t pipeline = m_graphics->createPipeline(desc);
        if (!pipeline.valid()) {
            markFailed(entry, std::string{"pipeline: "} + m_graphics->lastError());
            return;
        }
        m_graphics->destroy(entry.pipeline);
        entry.pipeline = pipeline;
        entry.vertexVersion = vertexVersion;
        entry.fragmentVersion = fragmentVersion;
        entry.status = EMaterialStatus::kReady;
        entry.error.clear();
        entry.revision = m_nextRevision++;
        readLayout(entry);
    }

    // Where each parameter sits in the fragment shader's material block (fragment b1), from its reflection.
    void readLayout(Entry_t& entry) {
        const std::vector<MaterialParamDesc_t>& params = m_templates[entry.templateIndex].desc.parameters;
        entry.blockSize = 0;
        entry.offsets.assign(params.size(), -1);
        entry.sizes.assign(params.size(), 0);
        const ShaderReflection_t* reflection = m_shaders->reflection(entry.fragment);
        entry.samplerCount = reflection != nullptr ? reflection->samplerCount() : 0;
        if (reflection == nullptr) {
            return;
        }
        for (const ShaderUniformBlock_t& block : reflection->uniformBlocks) {
            if (block.slot != kMaterialParameterSlot) {
                continue;
            }
            entry.blockSize = block.size;
            for (std::size_t i = 0; i < params.size(); ++i) {
                const auto member = std::ranges::find(block.members, params[i].name, &ShaderUniformMember_t::name);
                if (member != block.members.end() && member->offset < block.size) {
                    const uint32_t memberSize = member->size != 0 ? member->size : byteSize(params[i].type);
                    entry.offsets[i] = static_cast<int32_t>(member->offset);
                    entry.sizes[i] = std::min({memberSize, byteSize(params[i].type), block.size - member->offset});
                }
            }
        }
    }

    GpuShaderHandle_t gpuShader(ShaderId_t id, uint32_t version, EShaderStage stage) {
        GpuShader_t& cached = m_gpuShaders[id];
        if (cached.handle.valid() && cached.version == version) {
            return cached.handle;
        }
        const ShaderBytecode_t* bytecode = m_shaders->bytecode(id, m_target);
        const ShaderReflection_t* reflection = m_shaders->reflection(id);
        if (bytecode == nullptr || reflection == nullptr) {
            return {};
        }
        const GpuShaderHandle_t handle = m_graphics->createShader({.stage = stage,
                                                                   .format = m_format,
                                                                   .code = std::as_bytes(std::span{bytecode->bytes}),
                                                                   .entryPoint = bytecode->entry.c_str(),
                                                                   .uniformBufferCount = reflection->uniformBufferCount(),
                                                                   .samplerCount = reflection->samplerCount(),
                                                                   .storageBufferCount = reflection->storageBufferCount(),
                                                                   .debugName = "material"});
        if (handle.valid()) {
            m_graphics->destroy(cached.handle);  // pipelines made from it keep working; new ones use the new code
            cached = {.version = version, .handle = handle};
        }
        return handle;
    }

    GpuShaderHandle_t gpuShaderHandle(ShaderId_t id) const {
        const auto found = m_gpuShaders.find(id);
        return found != m_gpuShaders.end() ? found->second.handle : GpuShaderHandle_t{};
    }

    static GpuPipelineDesc_t pipelineDesc(const MaterialTemplateDesc_t& material, const MaterialPassDesc_t& pass) {
        const MaterialRenderState_t& state = material.state;
        const bool color = pass.kind == EMaterialPass::kColor;
        const bool hasDepth = pass.depthFormat != EGpuFormat::kUndefined;
        GpuPipelineDesc_t desc;
        desc.vertexLayout = pass.vertexLayout;
        desc.topology = pass.topology;
        desc.cull = state.cull;
        desc.frontCounterClockwise = pass.frontCounterClockwise;
        desc.depth = {.test = hasDepth && (state.depthTest || !color),
                      .write = hasDepth && (state.depthWrite || !color),
                      .compare = state.depthCompare};
        desc.colorTargetCount = std::min(pass.colorTargetCount, kGpuMaxColorTargets);
        for (uint32_t i = 0; i < desc.colorTargetCount; ++i) {
            desc.colorTargets[i] = {.format = pass.colorFormats[i], .blend = color ? state.blend : EGpuBlend::kNone};
        }
        desc.depthFormat = pass.depthFormat;
        desc.depthBiasConstant = pass.depthBiasConstant;
        desc.depthBiasSlope = pass.depthBiasSlope;
        desc.depthBiasClamp = pass.depthBiasClamp;
        return desc;
    }

    // ------------------------------------------------------------------ prepare
    void prepareOne(MaterialId_t id, uint32_t passIndex, EMaterialVariant variant, PreparedMaterial_t& out) {
        Instance_t* instance = findInstance(id);
        if (instance == nullptr) {
            return;  // kInvalid
        }
        const Template_t& t = m_templates[instance->templateIndex];
        out.queue = t.desc.state.queue;
        EMaterialStatus status = EMaterialStatus::kReady;
        if (t.state == EMaterialTemplateState::kLoading) {
            status = EMaterialStatus::kFallback;
        } else if (t.state == EMaterialTemplateState::kFailed) {
            status = EMaterialStatus::kError;
        } else {
            const uint32_t entryIndex = entryFor(instance->templateIndex, passIndex, variant);
            Entry_t& entry = m_entries[entryIndex];
            resolve(entry);
            if (entry.status == EMaterialStatus::kSkipped) {
                out.status = EMaterialStatus::kSkipped;
                return;
            }
            if (entry.status == EMaterialStatus::kReady) {
                fillOwn(*instance, id.index, entryIndex, out);
                return;
            }
            status = entry.status;
        }
        const uint32_t standIn = entryFor(status == EMaterialStatus::kError ? kErrorTemplate : kFallbackTemplate, passIndex, variant);
        resolve(m_entries[standIn]);
        const Entry_t& entry = m_entries[standIn];
        out.pipeline = entry.status == EMaterialStatus::kReady ? entry.pipeline : GpuPipelineHandle_t{};
        out.status = status;
        out.sortKey = sortKey(out.queue, standIn, 0, id.index);
    }

    void fillOwn(Instance_t& instance, uint32_t instanceIndex, uint32_t entryIndex, PreparedMaterial_t& out) {
        const Entry_t& entry = m_entries[entryIndex];
        Prepared_t& prepared = preparedFor(instance, entryIndex);
        if (prepared.entryRevision != entry.revision || prepared.instanceRevision != instance.revision) {
            buildPrepared(instance, entry, prepared);
        }
        out.pipeline = entry.pipeline;
        out.parameters = prepared.block.empty() ? nullptr : prepared.block.data();
        out.parameterSize = static_cast<uint32_t>(prepared.block.size());
        out.textures = prepared.bindings;
        out.sortKey = sortKey(out.queue, entryIndex, prepared.textureHash, instanceIndex);
        out.status = EMaterialStatus::kReady;
        out.ready = true;
    }

    static Prepared_t& preparedFor(Instance_t& instance, uint32_t entryIndex) {
        for (auto& [index, prepared] : instance.prepared) {
            if (index == entryIndex) {
                return *prepared;
            }
        }
        return *instance.prepared.emplace_back(entryIndex, std::make_unique<Prepared_t>()).second;
    }

    void buildPrepared(const Instance_t& instance, const Entry_t& entry, Prepared_t& prepared) const {
        const MaterialTemplateDesc_t& desc = m_templates[instance.templateIndex].desc;
        prepared.block.assign(entry.blockSize, std::byte{0});
        for (std::size_t i = 0; i < desc.parameters.size() && i < entry.offsets.size(); ++i) {
            if (entry.offsets[i] < 0) {
                continue;
            }
            const MaterialParamDesc_t& param = desc.parameters[i];
            const std::array<std::byte, 16> bytes = packValue(param.type, instance.values[i].value_or(param.defaultValue));
            std::memcpy(prepared.block.data() + entry.offsets[i], bytes.data(), entry.sizes[i]);
        }
        prepared.bindings.clear();
        const uint32_t slots = std::min(entry.samplerCount, kMaterialFirstLightingTextureSlot);
        for (uint32_t slot = 0; slot < slots; ++slot) {
            prepared.bindings.push_back(binding(instance, desc, slot));
        }
        prepared.textureHash = hashBindings(prepared.bindings);
        prepared.entryRevision = entry.revision;
        prepared.instanceRevision = instance.revision;
    }

    // The texture at a material slot: the instance's, the template's default, or white for a slot it does not name.
    MaterialTextureBinding_t binding(const Instance_t& instance, const MaterialTemplateDesc_t& desc, uint32_t slot) const {
        MaterialTextureBinding_t result{.stage = EShaderStage::kFragment, .slot = slot, .sampler = m_sampler};
        if (slot >= desc.textures.size()) {
            result.texture = m_defaultTextures[static_cast<std::size_t>(EMaterialTextureDefault::kWhite)];
            return result;
        }
        const UserTexture_t& user = instance.textures[slot];
        result.texture = user.texture.valid() ? user.texture
                                              : m_defaultTextures[static_cast<std::size_t>(desc.textures[slot].defaultTexture)];
        result.sampler = user.sampler.valid() ? user.sampler : m_sampler;
        return result;
    }

    // ------------------------------------------------------------------ data
    MaterialsDesc_t m_desc;
    IGraphics* m_graphics = nullptr;
    IShaders* m_shaders = nullptr;
    EGpuShaderFormat m_format = EGpuShaderFormat::kSpirv;
    EShaderTarget m_target = EShaderTarget::kSpirv;
    std::string m_lastError;
    uint32_t m_epoch = 1;
    uint32_t m_nextGeneration = 1;  // never reset: an id of an earlier initialize never resolves again
    uint32_t m_nextRevision = 1;
    uint64_t m_fileReloads = 0;

    std::vector<Template_t> m_templates;
    std::map<std::string, uint32_t, std::less<>> m_templateNames;
    std::map<std::string, uint32_t, std::less<>> m_files;
    std::vector<Pass_t> m_passes;
    std::vector<Instance_t> m_instances;
    std::vector<uint32_t> m_freeInstances;
    std::vector<Entry_t> m_entries;
    std::map<std::tuple<uint32_t, uint32_t, uint8_t>, uint32_t> m_entryIndex;
    std::unordered_map<ShaderId_t, GpuShader_t> m_gpuShaders;
    std::set<ShaderId_t> m_requested;

    std::array<GpuTextureHandle_t, 3> m_defaultTextures{};  // by EMaterialTextureDefault
    GpuSamplerHandle_t m_sampler;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CMaterials, IMaterials, kMaterialsInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
