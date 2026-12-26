// CMaterialSystem: shaders, the pipeline cache (one entry per template, pass and variant) and prepare().
#include "engine/materials/system/material_system.hpp"

#include "engine/interface/gpu_shader.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/materials/templates/templates.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

namespace zigzag {
namespace {

using material_templates::kErrorIndex;
using material_templates::kFallbackIndex;

// By EMaterialPass.
constexpr std::array kPassDefines{"ZIGZAG_PASS_COLOR", "ZIGZAG_PASS_DEPTH", "ZIGZAG_PASS_SHADOW", "ZIGZAG_PASS_SURFACE",
                                  "ZIGZAG_PASS_MOTION"};

// "": the renderer binds everything the surface shader reads. It has no lights in that pass.
std::string surfaceFault(const ShaderReflection_t* fragment) {
    if (fragment == nullptr) {
        return {};
    }
    const bool lights = fragment->samplerCount() > kMaterialFirstLightingTextureSlot || !fragment->storageBuffers.empty() ||
                        fragment->uniformBufferCount() > kMaterialLightSlot;
    return lights ? "the surface shader reads lights: include lighting.hlsli only #ifdef ZIGZAG_PASS_COLOR, and use fragment uniform "
                    "blocks b0 and b1 and textures t0 to t7 only"
                  : "";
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

GpuPipelineDesc_t pipelineDesc(const MaterialTemplateDesc_t& material, const MaterialPassDesc_t& pass) {
    const MaterialRenderState_t& state = material.state;
    const bool color = pass.kind == EMaterialPass::kColor || pass.kind == EMaterialPass::kSurface;  // the material's own state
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

}  // namespace

// ---------------------------------------------------------------------------
// shaders
// ---------------------------------------------------------------------------

// The stand-ins' plain colour shaders are asked for now, so they are ready before the first material needs them.
void CMaterialSystem::warmStandIns() {
    for (const uint32_t index : {kFallbackIndex, kErrorIndex}) {
        std::ignore = requestShader(index, EMaterialPass::kColor, EMaterialVariant::kNone, true, false);
        std::ignore = requestShader(index, EMaterialPass::kColor, EMaterialVariant::kNone, false, false);
    }
}

ShaderId_t CMaterialSystem::requestShader(uint32_t templateIndex, EMaterialPass pass, EMaterialVariant variant, bool vertex,
                                          bool noVertexInput) {
    const MaterialTemplateDesc_t& desc = m_templates[templateIndex].desc;
    const MaterialShaderDesc_t& shader = material_templates::shaderOf(desc, pass);
    const bool standIn = templateIndex == kFallbackIndex || templateIndex == kErrorIndex;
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
    if (desc.state.sceneDepth && !vertex && pass == EMaterialPass::kColor) {
        options.defines.push_back({.name = "ZIGZAG_SCENE_DEPTH"});
    }
    options.defines.insert(options.defines.end(), shader.defines.begin(), shader.defines.end());
    return loadShader(shader.shader, options);
}

ShaderId_t CMaterialSystem::loadShader(const std::string& file, const ShaderOptions_t& options) {
    const ShaderId_t id = m_shaders->load(file, options);
    if (id != 0) {
        m_requested.insert(id);
    }
    return id;
}

// A template without a surface shader: the vertex shader of its colour pass, which alone knows where its vertices go, with a
// fragment shader of the engine that reads only the position on the screen.
void CMaterialSystem::requestSurfaceFallback(Entry_t& entry) {
    entry.vertex = requestShader(entry.templateIndex, EMaterialPass::kColor, entry.variant, true, false);
    entry.fragment = loadShader("material_fallback", {.kind = EShaderKind::kFragment, .entry = "fragment_surface",
                                                      .defines = {{.name = kPassDefines[static_cast<std::size_t>(EMaterialPass::kSurface)]}}});
}

void CMaterialSystem::reportSurfaceFallback(uint32_t templateIndex) {
    Template_t& t = m_templates[templateIndex];
    if (t.surfaceReported || templateIndex == kFallbackIndex || templateIndex == kErrorIndex || !t.desc.surface.shader.empty() ||
        !material_templates::hasSurface(t.desc)) {
        return;
    }
    t.surfaceReported = true;
    if (t.desc.state.queue == EMaterialQueue::kAlphaTest) {
        ZIGZAG_LOG_WARN("materials", "{}: missing in the surface pass, its holes are not known: set MaterialTemplateDesc_t::surface to a "
                        "shader that clips and returns surfaceOutput() (docs/materials.md)", t.desc.name);
    } else {
        ZIGZAG_LOG_INFO("materials", "{}: the surface pass draws the normals of its triangles and roughness 1: set "
                        "MaterialTemplateDesc_t::surface for its own (docs/materials.md)", t.desc.name);
    }
}

// Every material has the engine's fragment shader here, which compares the depth. The vertex shader is the material's own or places
// the mesh by its transform and bones.
void CMaterialSystem::requestMotion(Entry_t& entry) {
    const ShaderDefine_t pass{.name = kPassDefines[static_cast<std::size_t>(EMaterialPass::kMotion)]};
    entry.fragment = loadShader("material_fallback", {.kind = EShaderKind::kFragment, .entry = "fragment_motion", .defines = {pass}});
    if (!m_templates[entry.templateIndex].desc.motion.shader.empty()) {
        entry.vertex = requestShader(entry.templateIndex, EMaterialPass::kMotion, entry.variant, true, false);
        return;
    }
    ShaderOptions_t options{.kind = EShaderKind::kVertex, .entry = "vertex_motion", .defines = {pass}};
    if (hasFlag(entry.variant, EMaterialVariant::kSkinned)) {
        options.defines.push_back({.name = "ZIGZAG_SKINNED"});
    }
    if (hasFlag(entry.variant, EMaterialVariant::kInstanced)) {
        options.defines.push_back({.name = "ZIGZAG_INSTANCED"});
    }
    entry.vertex = loadShader("material_fallback", options);
}

void CMaterialSystem::reportMotionFallback(uint32_t templateIndex) {
    Template_t& t = m_templates[templateIndex];
    const std::string& shader = t.desc.passes[static_cast<std::size_t>(EMaterialPass::kColor)].shader;
    const bool byTransform = shader == "material_lit" || shader == "material_unlit" || shader == "material_fallback";
    if (t.motionReported || byTransform || !t.desc.motion.shader.empty() || !material_templates::hasSurface(t.desc)) {
        return;
    }
    t.motionReported = true;
    ZIGZAG_LOG_INFO("materials", "{}: the motion pass places its vertices by transform and bones. If {}.hlsl moves them in another way (wind, "
                    "a field of view of its own), end it with ZIGZAG_MOTION_VERTEX and set MaterialTemplateDesc_t::motion (docs/materials.md)",
                    t.desc.name, shader);
}

void CMaterialSystem::onShaderChanged(ShaderId_t id, void* user) {
    for (Entry_t& entry : static_cast<CMaterialSystem*>(user)->m_entries) {
        if (entry.alive && (entry.vertex == id || entry.fragment == id)) {
            entry.dirty = true;
        }
    }
}

GpuShaderHandle_t CMaterialSystem::gpuShader(ShaderId_t id, uint32_t version, EShaderStage stage, std::string& error) {
    GpuShader_t& cached = m_gpuShaders[id];
    if (cached.handle.valid() && cached.version == version) {
        return cached.handle;
    }
    const GpuShaderHandle_t handle = makeGpuShader(*m_graphics, *m_shaders, id, stage, "material", error);
    if (handle.valid()) {
        m_graphics->destroy(cached.handle);  // pipelines made from it keep working; new ones use the new code
        cached = {.version = version, .handle = handle};
    }
    return handle;
}

GpuShaderHandle_t CMaterialSystem::gpuShaderHandle(ShaderId_t id) const {
    const auto found = m_gpuShaders.find(id);
    return found != m_gpuShaders.end() ? found->second.handle : GpuShaderHandle_t{};
}

// ---------------------------------------------------------------------------
// pipeline cache
// ---------------------------------------------------------------------------

uint32_t CMaterialSystem::entryFor(uint32_t templateIndex, uint32_t passIndex, EMaterialVariant variant) {
    const std::tuple key{templateIndex, passIndex, static_cast<uint8_t>(variant)};
    if (const auto found = m_entryIndex.find(key); found != m_entryIndex.end()) {
        return found->second;
    }
    const Template_t& t = m_templates[templateIndex];
    const MaterialPassDesc_t& pass = m_passes[passIndex].desc;
    Entry_t entry{.templateIndex = templateIndex, .passIndex = passIndex, .variant = variant};
    entry.name = t.desc.name + "/" + pass.name;
    entry.revision = m_nextRevision++;
    if (pass.kind == EMaterialPass::kSurface) {
        reportSurfaceFallback(templateIndex);
    } else if (pass.kind == EMaterialPass::kMotion) {
        reportMotionFallback(templateIndex);
    }
    if (material_templates::skippedIn(t.desc, pass.kind)) {
        entry.status = EMaterialStatus::kSkipped;
        entry.dirty = false;
    } else if (pass.kind == EMaterialPass::kSurface && t.desc.surface.shader.empty()) {
        requestSurfaceFallback(entry);
    } else if (pass.kind == EMaterialPass::kMotion) {
        requestMotion(entry);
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

void CMaterialSystem::destroyEntries(uint32_t templateIndex) {
    for (uint32_t i = 0; i < m_entries.size(); ++i) {
        Entry_t& entry = m_entries[i];
        if (entry.alive && entry.templateIndex == templateIndex) {
            m_graphics->destroy(entry.pipeline);
            entry = Entry_t{.alive = false};
            std::erase_if(m_entryIndex, [i](const auto& item) { return item.second == i; });
        }
    }
}

void CMaterialSystem::markFailed(Entry_t& entry, std::string error) {
    m_graphics->destroy(entry.pipeline);
    entry.pipeline = {};
    entry.status = EMaterialStatus::kError;
    entry.error = entry.name + ": " + error;
    entry.revision = m_nextRevision++;
    m_templates[entry.templateIndex].shaderError = entry.error;
    ZIGZAG_LOG_WARN("materials", "{}", entry.error);
}

// Looks at the shaders of a dirty entry: compiling, failed, or ready (then the pipeline is (re)built).
void CMaterialSystem::resolve(Entry_t& entry) {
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

void CMaterialSystem::build(Entry_t& entry, uint32_t vertexVersion, uint32_t fragmentVersion) {
    std::string error;
    if (m_passes[entry.passIndex].desc.kind == EMaterialPass::kSurface) {
        if (std::string fault = surfaceFault(m_shaders->reflection(entry.fragment)); !fault.empty()) {
            const ShaderInfo_t info = m_shaders->info(entry.fragment);
            markFailed(entry, info.name + " (" + info.options.entry + "): " + fault);
            return;
        }
    }
    const GpuShaderHandle_t vertex = gpuShader(entry.vertex, vertexVersion, EShaderStage::kVertex, error);
    const GpuShaderHandle_t fragment = gpuShader(entry.fragment, fragmentVersion, EShaderStage::kFragment, error);
    if (!vertex.valid() || !fragment.valid()) {
        markFailed(entry, "shader object: " + error);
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
void CMaterialSystem::readLayout(Entry_t& entry) {
    const std::vector<MaterialParamDesc_t>& params = m_templates[entry.templateIndex].desc.parameters;
    entry.blockSize = 0;
    entry.offsets.assign(params.size(), -1);
    entry.sizes.assign(params.size(), 0);
    if (m_passes[entry.passIndex].desc.kind == EMaterialPass::kMotion) {
        entry.samplerCount = 0;  // the renderer binds the one texture of fragment_motion
        return;
    }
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

GpuPipelineDesc_t CMaterialSystem::describe(MaterialId_t material, MaterialPassId_t pass, EMaterialVariant variant) const {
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

// ---------------------------------------------------------------------------
// prepare
// ---------------------------------------------------------------------------

void CMaterialSystem::prepare(std::span<const MaterialId_t> materials, MaterialPassId_t pass, EMaterialVariant variant,
                              std::span<PreparedMaterial_t> out) {
    const bool passOk = findPass(pass) != nullptr;
    const std::size_t count = std::min(materials.size(), out.size());
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = PreparedMaterial_t{};
        if (passOk) {
            prepareOne(materials[i], pass.index, variant, out[i]);
        }
    }
}

void CMaterialSystem::prepareOne(MaterialId_t id, uint32_t passIndex, EMaterialVariant variant, PreparedMaterial_t& out) {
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
    const uint32_t standIn = entryFor(status == EMaterialStatus::kError ? kErrorIndex : kFallbackIndex, passIndex, variant);
    resolve(m_entries[standIn]);
    const Entry_t& entry = m_entries[standIn];
    out.pipeline = entry.status == EMaterialStatus::kReady ? entry.pipeline : GpuPipelineHandle_t{};
    out.status = status;
    out.sortKey = sortKey(out.queue, standIn, 0, id.index);
}

void CMaterialSystem::fillOwn(Instance_t& instance, uint32_t instanceIndex, uint32_t entryIndex, PreparedMaterial_t& out) {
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
    // A shader that never reads it has no such slot (samplerCount stops below).
    out.sceneDepth = m_templates[instance.templateIndex].desc.state.sceneDepth && entry.samplerCount > kMaterialSceneDepthSlot;
    out.ownMotion = m_passes[entry.passIndex].desc.kind == EMaterialPass::kMotion &&
                    !m_templates[instance.templateIndex].desc.motion.shader.empty();
}

CMaterialSystem::Prepared_t& CMaterialSystem::preparedFor(Instance_t& instance, uint32_t entryIndex) {
    for (auto& [index, prepared] : instance.prepared) {
        if (index == entryIndex) {
            return *prepared;
        }
    }
    return *instance.prepared.emplace_back(entryIndex, std::make_unique<Prepared_t>()).second;
}

void CMaterialSystem::buildPrepared(const Instance_t& instance, const Entry_t& entry, Prepared_t& prepared) const {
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

// The texture at a material slot: the instance's, the template's default, or white for a slot it does not name (very
// far in the scene depth slot).
MaterialTextureBinding_t CMaterialSystem::binding(const Instance_t& instance, const MaterialTemplateDesc_t& desc, uint32_t slot) const {
    MaterialTextureBinding_t result{.stage = EShaderStage::kFragment, .slot = slot, .sampler = m_sampler};
    if (desc.state.sceneDepth && slot == kMaterialSceneDepthSlot) {
        result.texture = m_farDepth;
        result.sampler = m_farDepthSampler;
        return result;
    }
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

}  // namespace zigzag
