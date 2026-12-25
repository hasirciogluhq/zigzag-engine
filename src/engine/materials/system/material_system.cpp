#include "engine/materials/system/material_system.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/materials/files/material_file.hpp"
#include "engine/materials/templates/templates.hpp"

#include <algorithm>

namespace zigzag {
namespace {

constexpr uint32_t kInvalidIndex = ~0u;

bool acceptsVec(EMaterialParamType type) {
    return type == EMaterialParamType::kVec2 || type == EMaterialParamType::kVec3 || type == EMaterialParamType::kVec4;
}

}  // namespace

bool CMaterialSystem::fail(std::string message) {
    m_lastError = std::move(message);
    ZIGZAG_LOG_WARN("materials", "{}", m_lastError);
    return false;
}

// ---------------------------------------------------------------------------
// lifecycle
// ---------------------------------------------------------------------------

bool CMaterialSystem::initialize(const MaterialsDesc_t& desc) {
    shutdown();
    ++m_epoch;
    if (desc.graphics == nullptr || desc.shaders == nullptr) {
        return fail("initialize: graphics and shaders are required");
    }
    m_desc = desc;
    m_graphics = desc.graphics;
    m_shaders = desc.shaders;
    defineVars();
    if (!createDefaults()) {
        const std::string reason = m_lastError;
        shutdown();
        return fail(reason);
    }
    m_shaders->onChanged(&CMaterialSystem::onShaderChanged, this);
    createBuiltIns();
    warmStandIns();
    m_lastError.clear();
    return true;
}

void CMaterialSystem::shutdown() {
    if (m_graphics == nullptr) {
        return;
    }
    m_shaders->removeOnChanged(&CMaterialSystem::onShaderChanged, this);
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
    m_graphics->destroy(m_farDepth);
    m_graphics->destroy(m_farDepthSampler);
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
    m_farDepth = {};
    m_farDepthSampler = {};
    m_fileReloads = 0;
    m_graphics = nullptr;
    m_shaders = nullptr;
    ++m_epoch;  // loads still running are dropped
}

void CMaterialSystem::defineVars() {
    if (m_desc.vars == nullptr) {
        return;
    }
    std::ignore = m_desc.vars->define({.name = "mat_hot_reload", .description = "Reload changed material files", .defaultValue = true});
    std::ignore = m_desc.vars->define({.name = "mat_anisotropy",
                                       .description = "Anisotropic filtering of material textures (read at initialize)",
                                       .defaultValue = 8.0f,
                                       .minimum = 1.0f,
                                       .maximum = 16.0f});
}

bool CMaterialSystem::createDefaults() {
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

void CMaterialSystem::ensureFarDepth() {
    if (m_farDepth.valid()) {
        return;
    }
    constexpr float kFar = 1e9f;
    m_farDepth = m_graphics->createTexture(
        {.width = 1, .height = 1, .format = EGpuFormat::kR32Float, .usage = EGpuTextureUsage::kSampled, .debugName = "material far depth"},
        std::as_bytes(std::span{&kFar, 1}));
    m_farDepthSampler = m_graphics->createSampler({.minFilter = EGpuFilter::kNearest,
                                                   .magFilter = EGpuFilter::kNearest,
                                                   .mipFilter = EGpuFilter::kNearest,
                                                   .debugName = "material far depth"});
    if (!m_farDepth.valid() || !m_farDepthSampler.valid()) {
        fail(std::string{"far depth texture / sampler: "} + m_graphics->lastError());
    }
}

void CMaterialSystem::createBuiltIns() {
    for (const MaterialTemplateDesc_t& desc : material_templates::builtIn()) {
        std::ignore = createTemplate(desc);
    }
}

void CMaterialSystem::pump() {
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

MaterialsStats_t CMaterialSystem::stats() const {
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

// ---------------------------------------------------------------------------
// templates
// ---------------------------------------------------------------------------

MaterialTemplateId_t CMaterialSystem::createTemplate(const MaterialTemplateDesc_t& desc) {
    if (m_graphics == nullptr) {
        return {};
    }
    if (std::optional<std::string> error = material_templates::validate(desc)) {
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

MaterialTemplateId_t CMaterialSystem::loadTemplate(std::string_view file) {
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

MaterialTemplateId_t CMaterialSystem::findTemplate(std::string_view name) const {
    const auto found = m_templateNames.find(std::string{name});
    if (found == m_templateNames.end()) {
        return {};
    }
    return {.index = found->second, .generation = m_templates[found->second].generation};
}

MaterialTemplateInfo_t CMaterialSystem::templateInfo(MaterialTemplateId_t id) const {
    const Template_t* t = findTemplateSlot(id);
    if (t == nullptr) {
        return {.error = "invalid template id"};
    }
    return {.name = t->desc.name, .file = t->file, .state = t->state, .revision = t->revision,
            .error = t->error.empty() ? t->shaderError : t->error, .desc = t->desc};
}

const CMaterialSystem::Template_t* CMaterialSystem::findTemplateSlot(MaterialTemplateId_t id) const {
    return id.index < m_templates.size() && id.generation != 0 && m_templates[id.index].generation == id.generation
               ? &m_templates[id.index]
               : nullptr;
}

// A new description for a template: its pipelines go, its instances keep their values by name.
void CMaterialSystem::setDesc(uint32_t index, const MaterialTemplateDesc_t& desc) {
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
    if (desc.state.sceneDepth) {
        ensureFarDepth();
    }
    m_templateNames[desc.name] = index;
    ++t.revision;
    t.shaderError.clear();
}

void CMaterialSystem::remap(Instance_t& instance, const MaterialTemplateDesc_t& from, const MaterialTemplateDesc_t& to) {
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

// ---------------------------------------------------------------------------
// material files
// ---------------------------------------------------------------------------

void CMaterialSystem::startLoad(uint32_t index) {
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

std::expected<MaterialTemplateDesc_t, std::string> CMaterialSystem::descFromFile(uint32_t index, const ParsedFile& parsed) const {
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
    if (std::optional<std::string> error = material_templates::validate(*desc)) {
        return std::unexpected(*error);
    }
    const auto owner = m_templateNames.find(desc->name);
    if (owner != m_templateNames.end() && owner->second != index) {
        return std::unexpected("the name is in use: " + desc->name);
    }
    return desc;
}

void CMaterialSystem::applyFile(uint32_t index, const ParsedFile& parsed) {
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

// ---------------------------------------------------------------------------
// passes
// ---------------------------------------------------------------------------

MaterialPassId_t CMaterialSystem::registerPass(const MaterialPassDesc_t& desc) {
    if (m_graphics == nullptr) {
        return {};
    }
    m_passes.push_back({.generation = nextGeneration(), .desc = desc});
    return {.index = static_cast<uint32_t>(m_passes.size() - 1), .generation = m_passes.back().generation};
}

const CMaterialSystem::Pass_t* CMaterialSystem::findPass(MaterialPassId_t id) const {
    return id.index < m_passes.size() && id.generation != 0 && m_passes[id.index].generation == id.generation ? &m_passes[id.index]
                                                                                                              : nullptr;
}

// ---------------------------------------------------------------------------
// instances
// ---------------------------------------------------------------------------

MaterialId_t CMaterialSystem::create(MaterialTemplateId_t templateId) {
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

void CMaterialSystem::destroy(MaterialId_t material) {
    if (Instance_t* instance = findInstance(material)) {
        *instance = Instance_t{};
        m_freeInstances.push_back(material.index);
    }
}

MaterialTemplateId_t CMaterialSystem::templateOf(MaterialId_t material) const {
    const Instance_t* instance = findInstance(material);
    if (instance == nullptr) {
        return {};
    }
    return {.index = instance->templateIndex, .generation = m_templates[instance->templateIndex].generation};
}

CMaterialSystem::Instance_t* CMaterialSystem::findInstance(MaterialId_t id) {
    return id.index < m_instances.size() && id.generation != 0 && m_instances[id.index].alive &&
                   m_instances[id.index].generation == id.generation
               ? &m_instances[id.index]
               : nullptr;
}

uint32_t CMaterialSystem::parameterIndex(uint32_t templateIndex, std::string_view name) const {
    const std::vector<MaterialParamDesc_t>& params = m_templates[templateIndex].desc.parameters;
    const auto found = std::ranges::find(params, name, &MaterialParamDesc_t::name);
    return found == params.end() ? kInvalidIndex : static_cast<uint32_t>(found - params.begin());
}

bool CMaterialSystem::setValue(MaterialId_t material, std::string_view name, const glm::vec4& value, AcceptsFn accepts) {
    Instance_t* instance = findInstance(material);
    const uint32_t index = instance != nullptr ? parameterIndex(instance->templateIndex, name) : kInvalidIndex;
    if (index == kInvalidIndex || !accepts(m_templates[instance->templateIndex].desc.parameters[index].type)) {
        return false;
    }
    instance->values[index] = value;
    ++instance->revision;
    return true;
}

bool CMaterialSystem::setFloat(MaterialId_t material, std::string_view name, float value) {
    return setValue(material, name, glm::vec4{value, 0.0f, 0.0f, 0.0f},
                    [](EMaterialParamType type) { return type == EMaterialParamType::kFloat; });
}

bool CMaterialSystem::setVec(MaterialId_t material, std::string_view name, const glm::vec4& value) {
    return setValue(material, name, value, acceptsVec);
}

bool CMaterialSystem::setColor(MaterialId_t material, std::string_view name, const glm::vec4& srgb) {
    return setValue(material, name, srgb, [](EMaterialParamType type) { return type == EMaterialParamType::kColor; });
}

bool CMaterialSystem::setInt(MaterialId_t material, std::string_view name, int32_t value) {
    return setValue(material, name, glm::vec4{static_cast<float>(value), 0.0f, 0.0f, 0.0f},
                    [](EMaterialParamType type) { return type == EMaterialParamType::kInt; });
}

bool CMaterialSystem::setBool(MaterialId_t material, std::string_view name, bool value) {
    return setValue(material, name, glm::vec4{value ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f},
                    [](EMaterialParamType type) { return type == EMaterialParamType::kBool; });
}

bool CMaterialSystem::reset(MaterialId_t material, std::string_view name) {
    Instance_t* instance = findInstance(material);
    const uint32_t index = instance != nullptr ? parameterIndex(instance->templateIndex, name) : kInvalidIndex;
    if (index == kInvalidIndex) {
        return false;
    }
    instance->values[index].reset();
    ++instance->revision;
    return true;
}

bool CMaterialSystem::setTexture(MaterialId_t material, std::string_view name, GpuTextureHandle_t texture, GpuSamplerHandle_t sampler) {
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

std::string CMaterialSystem::lastError(MaterialId_t material) const {
    const Instance_t* instance = findInstance(material);
    if (instance == nullptr) {
        return "invalid material id";
    }
    const Template_t& t = m_templates[instance->templateIndex];
    return t.error.empty() ? t.shaderError : t.error;
}

}  // namespace zigzag
