#include "engine/lighting/system/lighting_system.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/lighting/math/lighting_math.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace zigzag {
namespace {

// The block without the light array (the array is the last member and nothing is padded).
constexpr std::size_t kHeaderBytes = sizeof(LightingUniforms_t) - sizeof(std::array<GpuLight_t, kLightingUniformLights>);

constexpr uint32_t kMaxLightMax = 4096;
constexpr uint32_t kMaxClusters = kLightingMaxTiles * kLightingMaxTiles * kLightingSlices;
constexpr uint32_t kOffAtlasSize = 16;  // shadows off: a tiny atlas so the binding stays valid

void defineVars(IVars* vars) {
    if (vars == nullptr) {
        return;
    }
    vars->define({.name = "light_max", .description = "Point and spot lights per view (lowest priority dropped)",
                  .defaultValue = 256, .flags = EVarFlags::kArchive, .minimum = 1.0f, .maximum = static_cast<float>(kMaxLightMax)});
    vars->define({.name = "shadow_quality", .description = "0 off, 1 low, 2 medium, 3 high (point light shadows)",
                  .defaultValue = 2, .flags = EVarFlags::kArchive, .minimum = 0.0f, .maximum = 3.0f});
    vars->define({.name = "shadow_distance", .description = "How far from the camera the sun casts shadows (metres)",
                  .defaultValue = 60.0f, .flags = EVarFlags::kArchive, .minimum = 1.0f, .maximum = 5000.0f});
    vars->define({.name = "shadow_cascades", .description = "Sun shadow cascades",
                  .defaultValue = 4, .flags = EVarFlags::kArchive, .minimum = 1.0f, .maximum = static_cast<float>(kLightingMaxCascades)});
    vars->define({.name = "shadow_atlas_size", .description = "Shadow atlas edge in pixels (a power of two)",
                  .defaultValue = 4096, .flags = EVarFlags::kArchive, .minimum = 256.0f, .maximum = 16384.0f});
    vars->define({.name = "shadow_bias", .description = "Multiplies every shadow bias (0: none)",
                  .defaultValue = 1.0f, .flags = EVarFlags::kArchive, .minimum = 0.0f, .maximum = 10.0f});
    vars->define({.name = "light_screen_occlusion", .description = "Post effects may darken the light per pixel (read at start)",
                  .defaultValue = false, .flags = EVarFlags::kArchive});
}

LightingSettings_t readSettings(const IVars* vars, bool clustered, uint32_t maxTextureSize) {
    LightingSettings_t settings;
    if (vars != nullptr) {
        settings.lightMax = static_cast<uint32_t>(std::max(vars->getInt("light_max"), 1));
        settings.quality = static_cast<uint32_t>(std::clamp(vars->getInt("shadow_quality"), 0, 3));
        settings.distance = std::max(vars->getFloat("shadow_distance"), 1.0f);
        settings.cascades = static_cast<uint32_t>(std::clamp(vars->getInt("shadow_cascades"), 1, static_cast<int>(kLightingMaxCascades)));
        settings.atlasSize = static_cast<uint32_t>(std::max(vars->getInt("shadow_atlas_size"), 256));
        settings.bias = std::max(vars->getFloat("shadow_bias"), 0.0f);
    }
    settings.lightMax = std::min(settings.lightMax, clustered ? kMaxLightMax : kLightingUniformLights);
    const uint32_t limit = maxTextureSize > 0 ? std::min(maxTextureSize, 16384u) : 16384u;
    settings.atlasSize = lighting::floorPowerOfTwo(std::min(settings.atlasSize, limit));
    return settings;
}

float kindValue(ELightKind kind) {
    switch (kind) {
        case ELightKind::kDirectional: return 0.0f;
        case ELightKind::kPoint: return 1.0f;
        case ELightKind::kSpot: return 2.0f;
    }
    return 1.0f;
}

GpuLight_t toGpu(const LightSource_t& light, int32_t firstShadow, uint32_t shadowCount) {
    return {.positionRange = glm::vec4{light.position, light.range},
            .directionType = glm::vec4{lighting::safeDirection(light.direction), kindValue(light.kind)},
            .colorIntensity = glm::vec4{light.color * light.intensity, 1.0f},
            .coneShadow = {std::cos(light.innerCone), std::cos(light.outerCone), static_cast<float>(firstShadow),
                           static_cast<float>(shadowCount)}};
}

// Sorts by priority (high first), distance (near first), order; keeps `limit`. Returns how many were dropped.
uint32_t keepBest(std::vector<LightCandidate_t>& lights, uint32_t limit) {
    std::ranges::sort(lights, [](const LightCandidate_t& a, const LightCandidate_t& b) {
        if (a.light.priority != b.light.priority) {
            return a.light.priority > b.light.priority;
        }
        if (a.distance != b.distance) {
            return a.distance < b.distance;
        }
        return a.order < b.order;
    });
    if (lights.size() <= limit) {
        return 0;
    }
    const auto dropped = static_cast<uint32_t>(lights.size() - limit);
    lights.resize(limit);
    return dropped;
}

}  // namespace

bool CLighting::initialize(const LightingDesc_t& desc) {
    shutdown();
    m_desc = desc;
    m_lastError.clear();
    defineVars(desc.vars);
    m_clustered = desc.graphics == nullptr || desc.graphics->capabilities().storageBuffers;
    if (desc.graphics == nullptr) {
        return true;
    }
    IGraphics& graphics = *desc.graphics;
    m_screenOcclusion = desc.vars != nullptr && desc.vars->getBool("light_screen_occlusion");
    if (m_screenOcclusion) {
        constexpr std::array<std::byte, 4> kWhite{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}};
        m_white = graphics.createTexture({.width = 1, .height = 1, .format = EGpuFormat::kRgba8Unorm, .debugName = "lighting white"}, kWhite);
        m_screenSampler = graphics.createSampler({.minFilter = EGpuFilter::kLinear, .magFilter = EGpuFilter::kLinear,
                                                  .mipFilter = EGpuFilter::kNearest, .debugName = "lighting_screen_occlusion"});
        if (!m_white.valid() || !m_screenSampler.valid()) {
            fail("lighting: the screen occlusion could not be created: " + std::string{graphics.lastError()});
            return false;
        }
    }
    m_sampler = graphics.createSampler({.minFilter = EGpuFilter::kLinear, .magFilter = EGpuFilter::kLinear,
                                        .mipFilter = EGpuFilter::kNearest, .compare = true,
                                        .compareOp = EGpuCompare::kLessEqual, .debugName = "lighting_shadow"});
    if (m_clustered) {
        m_clusterBuffer = graphics.createBuffer({.sizeBytes = kMaxClusters * static_cast<uint32_t>(sizeof(ClusterRange_t)),
                                                 .usage = EGpuBufferUsage::kStorage, .debugName = "lighting_clusters"}, {});
        m_indexBuffer = graphics.createBuffer({.sizeBytes = kLightingMaxIndices * 4u, .usage = EGpuBufferUsage::kStorage,
                                               .debugName = "lighting_indices"}, {});
    }
    if (!m_sampler.valid() || (m_clustered && (!m_clusterBuffer.valid() || !m_indexBuffer.valid()))) {
        fail("lighting: sampler or cluster buffers could not be created: " + std::string{graphics.lastError()});
        return false;
    }
    return ensureGpu(currentSettings());
}

void CLighting::shutdown() {
    if (m_desc.graphics != nullptr) {
        IGraphics& graphics = *m_desc.graphics;
        graphics.destroy(m_atlas);
        graphics.destroy(m_sampler);
        graphics.destroy(m_lightBuffer);
        graphics.destroy(m_clusterBuffer);
        graphics.destroy(m_indexBuffer);
        graphics.destroy(m_white);
        graphics.destroy(m_screenSampler);
    }
    m_white = m_occlusion = {};
    m_screenSampler = {};
    m_screenOcclusion = false;
    m_atlas = {};
    m_sampler = {};
    m_lightBuffer = m_clusterBuffer = m_indexBuffer = {};
    m_atlasSize = 0;
    m_lightCapacity = 0;
    m_bindings.clear();
    m_slots.clear();
    m_freeSlots.clear();
    m_submitted.clear();
    m_gpuLights.clear();
    m_ranges.clear();
    m_indices.clear();
    m_frameStats = {};
    m_desc = {};
}

// --- lights -----------------------------------------------------------------

LightHandle_t CLighting::create(const LightSource_t& light) {
    uint32_t index = 0;
    if (!m_freeSlots.empty()) {
        index = m_freeSlots.back();
        m_freeSlots.pop_back();
    } else {
        index = static_cast<uint32_t>(m_slots.size());
        m_slots.push_back({});
    }
    Slot_t& slot = m_slots[index];
    slot.light = light;
    slot.alive = true;
    return {index, slot.generation};
}

bool CLighting::set(LightHandle_t handle, const LightSource_t& light) {
    Slot_t* slot = resolve(handle);
    if (slot == nullptr) {
        return false;
    }
    slot->light = light;
    return true;
}

void CLighting::destroy(LightHandle_t handle) {
    Slot_t* slot = resolve(handle);
    if (slot == nullptr) {
        return;
    }
    slot->alive = false;
    ++slot->generation;
    if (slot->generation == 0) {
        slot->generation = 1;
    }
    m_freeSlots.push_back(handle.index);
}

std::optional<LightSource_t> CLighting::get(LightHandle_t handle) const {
    const Slot_t* slot = find(handle);
    return slot != nullptr ? std::optional<LightSource_t>{slot->light} : std::nullopt;
}

const CLighting::Slot_t* CLighting::find(LightHandle_t handle) const {
    if (!handle.valid() || handle.index >= m_slots.size()) {
        return nullptr;
    }
    const Slot_t& slot = m_slots[handle.index];
    return slot.alive && slot.generation == handle.generation ? &slot : nullptr;
}

void CLighting::setEnvironment(const Environment_t& environment) {
    m_environment = environment;
    m_environment.probeCount = std::min(m_environment.probeCount, kLightingMaxReflectionProbes);
}

// --- per view ---------------------------------------------------------------

void CLighting::prepare(const LightingView_t& view, LightingFrame_t& frame) {
    const LightingSettings_t settings = currentSettings();
    if (m_desc.graphics != nullptr) {
        (void)ensureGpu(settings);
    }
    resetFrame(frame);
    m_uniforms = {};
    m_frameStats = {};

    const glm::mat4 viewProjection = view.projection * view.view;
    const glm::vec3 camera{glm::inverse(view.view)[3]};
    std::vector<LightCandidate_t> directional;
    std::vector<LightCandidate_t> local;
    gather(viewProjection, camera, directional, local);
    frame.droppedLights = keepBest(directional, kLightingMaxDirectional) + keepBest(local, settings.lightMax);

    for (uint32_t i = 0; i < directional.size(); ++i) {
        frame.lights.push_back({.handle = directional[i].handle, .submitted = directional[i].submitted,
                                .kind = ELightKind::kDirectional, .gpuIndex = i});
    }
    for (uint32_t i = 0; i < local.size(); ++i) {
        frame.lights.push_back({.handle = local[i].handle, .submitted = local[i].submitted, .kind = local[i].light.kind, .gpuIndex = i});
    }

    planShadows(view, settings, directional, local, frame);
    fillLights(directional, local, frame);
    fillSun(frame);
    buildClusters(view, local, frame);
    fillUniforms(view, viewProjection, settings, directional.size(), local.size(), frame);

    m_frameStats.directional = static_cast<uint32_t>(directional.size());
    m_frameStats.clustered = static_cast<uint32_t>(local.size());
    m_frameStats.dropped = frame.droppedLights;
    m_frameStats.shadowViews = static_cast<uint32_t>(frame.shadowViews.size());
    m_frameStats.droppedShadows = frame.droppedShadows;
    m_frameStats.clusterEntries = static_cast<uint32_t>(m_indices.size());
}

void CLighting::upload() {
    if (m_desc.graphics == nullptr || !m_clustered) {
        return;
    }
    IGraphics& graphics = *m_desc.graphics;
    if (!m_gpuLights.empty()) {
        graphics.updateBuffer(m_lightBuffer, 0, std::as_bytes(std::span{m_gpuLights}), EGpuUpdateMode::kDiscard);
    }
    if (!m_ranges.empty()) {
        graphics.updateBuffer(m_clusterBuffer, 0, std::as_bytes(std::span{m_ranges}), EGpuUpdateMode::kDiscard);
    }
    if (!m_indices.empty()) {
        graphics.updateBuffer(m_indexBuffer, 0, std::as_bytes(std::span{m_indices}), EGpuUpdateMode::kDiscard);
    }
}

std::vector<ShaderDefine_t> CLighting::shaderDefines() const {
    std::vector<ShaderDefine_t> defines;
    if (!m_clustered) {
        defines.push_back({.name = "ZIGZAG_LIGHTING_UNIFORM_LIGHTS"});
    }
    if (m_screenOcclusion) {
        defines.push_back({.name = "ZIGZAG_LIGHTING_SCREEN_OCCLUSION"});
    }
    return defines;
}

bool CLighting::setScreenOcclusion(GpuTextureHandle_t image) {
    if (!m_screenOcclusion) {
        return false;
    }
    m_occlusion = image;
    if (const auto binding = std::ranges::find(m_bindings, kLightingScreenOcclusionSlot, &LightingBinding_t::slot); binding != m_bindings.end()) {
        binding->texture = image.valid() ? image : m_white;
    }
    return true;
}

LightingStats_t CLighting::stats() const {
    LightingStats_t stats = m_frameStats;
    stats.lights = static_cast<uint32_t>(m_slots.size() - m_freeSlots.size());
    stats.submitted = static_cast<uint32_t>(m_submitted.size());
    stats.clusteredMode = m_clustered;
    return stats;
}

void CLighting::fail(std::string message) {
    m_lastError = std::move(message);
    ZIGZAG_LOG_ERROR("lighting", "{}", m_lastError);
}

LightingSettings_t CLighting::currentSettings() const {
    const uint32_t maxTexture = m_desc.graphics != nullptr ? m_desc.graphics->capabilities().maxTextureSize : 0;
    return readSettings(m_desc.vars, m_clustered, maxTexture);
}

// The atlas and the light buffer follow the settings; the bindings follow the resources.
bool CLighting::ensureGpu(const LightingSettings_t& settings) {
    IGraphics& graphics = *m_desc.graphics;
    bool changed = m_bindings.empty();
    const uint32_t atlasSize = settings.quality > 0 ? settings.atlasSize : kOffAtlasSize;
    if (atlasSize != m_atlasSize || !m_atlas.valid()) {
        graphics.destroy(m_atlas);
        m_atlasFormat = graphics.capabilities().depthFormat;
        m_atlas = graphics.createTexture({.width = atlasSize, .height = atlasSize, .format = m_atlasFormat,
                                          .usage = EGpuTextureUsage::kDepthTarget | EGpuTextureUsage::kSampled,
                                          .debugName = "lighting_shadow_atlas"}, {});
        m_atlasSize = m_atlas.valid() ? atlasSize : 0;
        changed = true;
    }
    if (m_clustered && (settings.lightMax > m_lightCapacity || !m_lightBuffer.valid())) {
        graphics.destroy(m_lightBuffer);
        m_lightBuffer = graphics.createBuffer({.sizeBytes = settings.lightMax * static_cast<uint32_t>(sizeof(GpuLight_t)),
                                               .usage = EGpuBufferUsage::kStorage, .debugName = "lighting_lights"}, {});
        m_lightCapacity = m_lightBuffer.valid() ? settings.lightMax : 0;
        changed = true;
    }
    if (!m_atlas.valid() || (m_clustered && !m_lightBuffer.valid())) {
        fail("lighting: shadow atlas or light buffer could not be created: " + std::string{graphics.lastError()});
        return false;
    }
    if (changed) {
        buildBindings();
    }
    return true;
}

void CLighting::buildBindings() {
    m_bindings.clear();
    const auto* bytes = reinterpret_cast<const std::byte*>(&m_uniforms);
    m_bindings.push_back({.kind = ELightingBinding::kUniform, .slot = kLightingUniformSlot,
                          .bytes = std::span{bytes, m_clustered ? kHeaderBytes : sizeof(LightingUniforms_t)},
                          .name = "lighting_block"});
    m_bindings.push_back({.kind = ELightingBinding::kTexture, .slot = kLightingShadowAtlasSlot, .texture = m_atlas,
                          .sampler = m_sampler, .name = "lighting_shadow_atlas"});
    if (m_screenOcclusion) {
        m_bindings.push_back({.kind = ELightingBinding::kTexture, .slot = kLightingScreenOcclusionSlot,
                              .texture = m_occlusion.valid() ? m_occlusion : m_white, .sampler = m_screenSampler,
                              .name = "lighting_screen_occlusion"});
    }
    if (m_clustered) {
        m_bindings.push_back({.kind = ELightingBinding::kStorageBuffer, .slot = kLightingLightsSlot, .buffer = m_lightBuffer,
                              .name = "lighting_lights"});
        m_bindings.push_back({.kind = ELightingBinding::kStorageBuffer, .slot = kLightingClustersSlot, .buffer = m_clusterBuffer,
                              .name = "lighting_clusters"});
        m_bindings.push_back({.kind = ELightingBinding::kStorageBuffer, .slot = kLightingIndicesSlot, .buffer = m_indexBuffer,
                              .name = "lighting_indices"});
    }
}

void CLighting::resetFrame(LightingFrame_t& frame) const {
    frame.lights.clear();
    frame.shadowViews.clear();
    frame.shadowAtlas = m_atlas;
    frame.shadowAtlasFormat = m_atlas.valid() ? m_atlasFormat : EGpuFormat::kUndefined;
    frame.shadowAtlasSize = m_atlasSize;
    frame.cascadeSplits = {};
    frame.cascadeCount = 0;
    frame.grid = {};
    frame.fog = m_environment.fog;
    frame.droppedLights = 0;
    frame.droppedShadows = 0;
}

// Handles first (slot order), then this frame's lights. Point / spot lights outside the view are left out.
void CLighting::gather(const glm::mat4& viewProjection, const glm::vec3& camera, std::vector<LightCandidate_t>& directional,
                       std::vector<LightCandidate_t>& local) const {
    const auto planes = lighting::frustumPlanes(viewProjection);
    uint32_t order = 0;
    const auto add = [&](const LightSource_t& light, LightHandle_t handle, uint32_t submitted) {
        LightCandidate_t candidate{.light = light, .handle = handle, .submitted = submitted, .order = order++};
        if (light.kind == ELightKind::kDirectional) {
            directional.push_back(candidate);
            return;
        }
        if (light.range <= 0.0f || !lighting::sphereInFrustum(planes, light.position, light.range)) {
            return;
        }
        candidate.distance = glm::length(light.position - camera);
        local.push_back(candidate);
    };
    for (uint32_t i = 0; i < m_slots.size(); ++i) {
        if (m_slots[i].alive) {
            add(m_slots[i].light, LightHandle_t{i, m_slots[i].generation}, ~0u);
        }
    }
    for (uint32_t i = 0; i < m_submitted.size(); ++i) {
        add(m_submitted[i], LightHandle_t{}, i);
    }
}

void CLighting::fillLights(const std::vector<LightCandidate_t>& directional, const std::vector<LightCandidate_t>& local,
                           const LightingFrame_t& frame) {
    for (uint32_t i = 0; i < directional.size(); ++i) {
        const VisibleLight_t& visible = frame.lights[i];
        m_uniforms.directional[i] = toGpu(directional[i].light, visible.firstShadow, visible.shadowCount);
    }
    m_gpuLights.clear();
    for (uint32_t i = 0; i < local.size(); ++i) {
        const VisibleLight_t& visible = frame.lights[directional.size() + i];
        m_gpuLights.push_back(toGpu(local[i].light, visible.firstShadow, visible.shadowCount));
    }
    if (!m_clustered) {
        const auto count = std::min<std::size_t>(m_gpuLights.size(), kLightingUniformLights);
        std::copy_n(m_gpuLights.begin(), count, m_uniforms.lights.begin());
    }
}

void CLighting::fillUniforms(const LightingView_t& view, const glm::mat4& viewProjection, const LightingSettings_t& settings,
                             std::size_t directional, std::size_t local, const LightingFrame_t& frame) {
    const Environment_t& env = m_environment;
    const ClusterGrid_t& grid = frame.grid;
    const glm::vec2 scaleBias = lighting::sliceScaleBias(grid);
    m_uniforms.view = view.view;
    m_uniforms.viewProjection = viewProjection;
    m_uniforms.counts = {static_cast<uint32_t>(directional), static_cast<uint32_t>(local),
                         static_cast<uint32_t>(frame.shadowViews.size()), frame.cascadeCount};
    m_uniforms.clusterGrid = {static_cast<float>(grid.tilesX), static_cast<float>(grid.tilesY), static_cast<float>(grid.slices), 0.0f};
    m_uniforms.clusterDepth = {scaleBias.x, scaleBias.y, grid.nearPlane, grid.farPlane};
    const bool flat = env.ambient.mode == EAmbientMode::kColor;
    m_uniforms.ambientSky = glm::vec4{(flat ? env.ambient.color : env.ambient.sky) * env.ambient.intensity, 1.0f};
    m_uniforms.ambientGround = glm::vec4{(flat ? env.ambient.color : env.ambient.ground) * env.ambient.intensity, 1.0f};
    m_uniforms.skyZenith = glm::vec4{env.sky.zenith, env.sky.sunDisc};
    m_uniforms.skyHorizon = glm::vec4{env.sky.horizon, 1.0f};
    m_uniforms.skyGround = glm::vec4{env.sky.ground, 1.0f};
    const float atlas = static_cast<float>(std::max(frame.shadowAtlasSize > 0 ? frame.shadowAtlasSize : settings.atlasSize, 1u));
    m_uniforms.shadowParams = {1.0f / atlas, settings.quality > 0 && !frame.shadowViews.empty() ? 1.0f : 0.0f,
                               view.jitter.x / static_cast<float>(std::max(view.width, 1u)),
                               view.jitter.y / static_cast<float>(std::max(view.height, 1u))};
    for (uint32_t c = 0; c < kLightingMaxCascades; ++c) {
        m_uniforms.cascadeSplits[static_cast<int>(c)] = c < frame.cascadeCount ? frame.cascadeSplits[c + 1] : 0.0f;
    }
}

}  // namespace zigzag
