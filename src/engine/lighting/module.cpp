#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/lighting/lighting_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <glm/vec4.hpp>

namespace zigzag {
namespace {

// --- GPU layouts: must match assets/shaders/lighting.hlsli exactly (float4 / uint4 / float4x4 only, no padding) ---

struct GpuLight_t {
    glm::vec4 positionRange;   // xyz: position, w: range
    glm::vec4 directionType;   // xyz: direction the light travels, w: 0 directional / 1 point / 2 spot
    glm::vec4 colorIntensity;  // rgb: colour * intensity
    glm::vec4 coneShadow;      // x: cos(inner), y: cos(outer), z: first shadow (-1: none), w: shadow count
};

struct GpuShadow_t {
    glm::mat4 atlasMatrix;
    glm::vec4 rect;    // uv min xy, max zw
    glm::vec4 params;  // x: depth bias, y: normal offset, z: perspective, w: slope depth bias
};

struct LightingUniforms_t {
    glm::mat4 view;
    glm::mat4 viewProjection;
    glm::uvec4 counts;        // directional, lights, shadow views, cascades
    glm::vec4 clusterGrid;    // tiles x, tiles y, slices
    glm::vec4 clusterDepth;   // slice scale, slice bias, near, far
    glm::vec4 ambientSky;
    glm::vec4 ambientGround;
    glm::vec4 skyZenith;      // w: sun disc
    glm::vec4 skyHorizon;
    glm::vec4 skyGround;
    glm::vec4 shadowParams;   // 1 / atlas size, shadows on
    glm::vec4 cascadeSplits;
    std::array<GpuLight_t, kLightingMaxDirectional> directional;
    std::array<GpuShadow_t, kLightingMaxShadows> shadows;
    std::array<GpuLight_t, kLightingUniformLights> lights;  // ZIGZAG_LIGHTING_UNIFORM_LIGHTS only
};

static_assert(sizeof(GpuLight_t) == 64);
static_assert(sizeof(GpuShadow_t) == 96);
static_assert(sizeof(LightingUniforms_t) == 128 + 10 * 16 + kLightingMaxDirectional * 64 + kLightingMaxShadows * 96 +
                                                kLightingUniformLights * 64);
static_assert(sizeof(LightingUniforms_t) <= kGpuMaxUniformBytes);
// The block without the light array (the array is the last member and nothing is padded).
constexpr std::size_t kHeaderBytes = sizeof(LightingUniforms_t) - sizeof(std::array<GpuLight_t, kLightingUniformLights>);

constexpr uint32_t kMaxLightMax = 4096;
constexpr uint32_t kMaxIndices = 1u << 17;  // light index list entries
constexpr uint32_t kMaxTiles = 16;
constexpr uint32_t kSlices = 24;
constexpr uint32_t kMaxClusters = kMaxTiles * kMaxTiles * kSlices;
constexpr uint32_t kOffAtlasSize = 16;  // shadows off: a tiny atlas so the binding stays valid

struct Settings_t {
    uint32_t lightMax = 256;
    uint32_t quality = 2;
    float distance = 60.0f;
    uint32_t cascades = 4;
    uint32_t atlasSize = 4096;
    float bias = 1.0f;
};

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
}

Settings_t readSettings(const IVars* vars, bool clustered, uint32_t maxTextureSize) {
    Settings_t settings;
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

// A light gathered for this view.
struct Candidate_t {
    LightSource_t light;
    LightHandle_t handle;
    uint32_t submitted = ~0u;
    uint32_t order = 0;  // handles first (slot order), then per-frame lights (submit order)
    float distance = 0.0f;
};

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

// Shadow square edges by quality: sun cascade, spot, point face (0: that kind casts no shadow).
struct TileSizes_t {
    uint32_t cascade = 0;
    uint32_t spot = 0;
    uint32_t pointFace = 0;
};

TileSizes_t tileSizes(uint32_t quality, uint32_t atlas) {
    switch (quality) {
        case 1: return {atlas / 8, atlas / 16, 0};
        case 2: return {atlas / 4, atlas / 8, 0};
        case 3: return {atlas / 4, atlas / 8, atlas / 16};
        default: return {};
    }
}

// One planned shadow request: which frame light, which kind, how many views.
struct ShadowPlan_t {
    uint32_t frameLight = 0;
    EShadowViewKind kind = EShadowViewKind::kCascade;
    uint32_t count = 1;
    uint32_t size = 0;
};

}  // namespace

// Interface: ILighting (Lighting001).
class CLighting final : public ILighting {
public:
    // No GPU calls at module exit: the device may be gone; the host calls shutdown() before it.

    bool initialize(const LightingDesc_t& desc) override {
        shutdown();
        m_desc = desc;
        m_lastError.clear();
        defineVars(desc.vars);
        m_clustered = desc.graphics == nullptr || desc.graphics->capabilities().storageBuffers;
        if (desc.graphics == nullptr) {
            return true;
        }
        IGraphics& graphics = *desc.graphics;
        m_sampler = graphics.createSampler({.minFilter = EGpuFilter::kLinear, .magFilter = EGpuFilter::kLinear,
                                            .mipFilter = EGpuFilter::kNearest, .compare = true,
                                            .compareOp = EGpuCompare::kLessEqual, .debugName = "lighting_shadow"});
        if (m_clustered) {
            m_clusterBuffer = graphics.createBuffer({.sizeBytes = kMaxClusters * static_cast<uint32_t>(sizeof(ClusterRange_t)),
                                                     .usage = EGpuBufferUsage::kStorage, .debugName = "lighting_clusters"}, {});
            m_indexBuffer = graphics.createBuffer({.sizeBytes = kMaxIndices * 4u, .usage = EGpuBufferUsage::kStorage,
                                                   .debugName = "lighting_indices"}, {});
        }
        if (!m_sampler.valid() || (m_clustered && (!m_clusterBuffer.valid() || !m_indexBuffer.valid()))) {
            fail("lighting: sampler or cluster buffers could not be created: " + std::string{graphics.lastError()});
            return false;
        }
        return ensureGpu(currentSettings());
    }

    void shutdown() override {
        if (m_desc.graphics != nullptr) {
            IGraphics& graphics = *m_desc.graphics;
            graphics.destroy(m_atlas);
            graphics.destroy(m_sampler);
            graphics.destroy(m_lightBuffer);
            graphics.destroy(m_clusterBuffer);
            graphics.destroy(m_indexBuffer);
        }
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

    const char* lastError() const override { return m_lastError.c_str(); }

    // --- lights ---
    LightHandle_t create(const LightSource_t& light) override {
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

    bool set(LightHandle_t handle, const LightSource_t& light) override {
        Slot_t* slot = resolve(handle);
        if (slot == nullptr) {
            return false;
        }
        slot->light = light;
        return true;
    }

    void destroy(LightHandle_t handle) override {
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

    std::optional<LightSource_t> get(LightHandle_t handle) const override {
        const Slot_t* slot = find(handle);
        return slot != nullptr ? std::optional<LightSource_t>{slot->light} : std::nullopt;
    }

    void beginFrame() override { m_submitted.clear(); }

    void submit(std::span<const LightSource_t> lights) override { m_submitted.insert(m_submitted.end(), lights.begin(), lights.end()); }

    // --- environment ---
    void setEnvironment(const Environment_t& environment) override {
        m_environment = environment;
        m_environment.probeCount = std::min(m_environment.probeCount, kLightingMaxReflectionProbes);
    }

    const Environment_t& environment() const override { return m_environment; }

    // --- per view ---
    void prepare(const LightingView_t& view, LightingFrame_t& frame) override {
        const Settings_t settings = currentSettings();
        if (m_desc.graphics != nullptr) {
            (void)ensureGpu(settings);
        }
        resetFrame(frame);
        m_uniforms = {};
        m_frameStats = {};

        const glm::mat4 viewProjection = view.projection * view.view;
        const glm::vec3 camera{glm::inverse(view.view)[3]};
        std::vector<Candidate_t> directional;
        std::vector<Candidate_t> local;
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
        buildClusters(view, local, frame);
        fillUniforms(view, viewProjection, settings, directional.size(), local.size(), frame);

        m_frameStats.directional = static_cast<uint32_t>(directional.size());
        m_frameStats.clustered = static_cast<uint32_t>(local.size());
        m_frameStats.dropped = frame.droppedLights;
        m_frameStats.shadowViews = static_cast<uint32_t>(frame.shadowViews.size());
        m_frameStats.droppedShadows = frame.droppedShadows;
        m_frameStats.clusterEntries = static_cast<uint32_t>(m_indices.size());
    }

    void upload() override {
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

    std::span<const LightingBinding_t> bindings() const override { return m_bindings; }

    std::vector<ShaderDefine_t> shaderDefines() const override {
        if (m_clustered) {
            return {};
        }
        return {ShaderDefine_t{.name = "ZIGZAG_LIGHTING_UNIFORM_LIGHTS"}};
    }

    bool clustered() const override { return m_clustered; }
    std::span<const ClusterRange_t> clusterRanges() const override { return m_ranges; }
    std::span<const uint32_t> clusterIndices() const override { return m_indices; }

    LightingStats_t stats() const override {
        LightingStats_t stats = m_frameStats;
        stats.lights = static_cast<uint32_t>(m_slots.size() - m_freeSlots.size());
        stats.submitted = static_cast<uint32_t>(m_submitted.size());
        stats.clusteredMode = m_clustered;
        return stats;
    }

private:
    struct Slot_t {
        LightSource_t light;
        uint32_t generation = 1;
        bool alive = false;
    };

    const Slot_t* find(LightHandle_t handle) const {
        if (!handle.valid() || handle.index >= m_slots.size()) {
            return nullptr;
        }
        const Slot_t& slot = m_slots[handle.index];
        return slot.alive && slot.generation == handle.generation ? &slot : nullptr;
    }

    Slot_t* resolve(LightHandle_t handle) { return const_cast<Slot_t*>(find(handle)); }

    void fail(std::string message) {
        m_lastError = std::move(message);
        ZIGZAG_LOG_ERROR("lighting", "{}", m_lastError);
    }

    Settings_t currentSettings() const {
        const uint32_t maxTexture = m_desc.graphics != nullptr ? m_desc.graphics->capabilities().maxTextureSize : 0;
        return readSettings(m_desc.vars, m_clustered, maxTexture);
    }

    // The atlas and the light buffer follow the settings; the bindings follow the resources.
    bool ensureGpu(const Settings_t& settings) {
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

    void buildBindings() {
        m_bindings.clear();
        const auto* bytes = reinterpret_cast<const std::byte*>(&m_uniforms);
        m_bindings.push_back({.kind = ELightingBinding::kUniform, .slot = kLightingUniformSlot,
                              .bytes = std::span{bytes, m_clustered ? kHeaderBytes : sizeof(LightingUniforms_t)},
                              .name = "lighting_block"});
        m_bindings.push_back({.kind = ELightingBinding::kTexture, .slot = kLightingShadowAtlasSlot, .texture = m_atlas,
                              .sampler = m_sampler, .name = "lighting_shadow_atlas"});
        if (m_clustered) {
            m_bindings.push_back({.kind = ELightingBinding::kStorageBuffer, .slot = kLightingLightsSlot, .buffer = m_lightBuffer,
                                  .name = "lighting_lights"});
            m_bindings.push_back({.kind = ELightingBinding::kStorageBuffer, .slot = kLightingClustersSlot, .buffer = m_clusterBuffer,
                                  .name = "lighting_clusters"});
            m_bindings.push_back({.kind = ELightingBinding::kStorageBuffer, .slot = kLightingIndicesSlot, .buffer = m_indexBuffer,
                                  .name = "lighting_indices"});
        }
    }

    void resetFrame(LightingFrame_t& frame) const {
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
    void gather(const glm::mat4& viewProjection, const glm::vec3& camera, std::vector<Candidate_t>& directional,
                std::vector<Candidate_t>& local) const {
        const auto planes = lighting::frustumPlanes(viewProjection);
        uint32_t order = 0;
        const auto add = [&](const LightSource_t& light, LightHandle_t handle, uint32_t submitted) {
            Candidate_t candidate{.light = light, .handle = handle, .submitted = submitted, .order = order++};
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

    // Sorts by priority (high first), distance (near first), order; keeps `limit`. Returns how many were dropped.
    static uint32_t keepBest(std::vector<Candidate_t>& lights, uint32_t limit) {
        std::ranges::sort(lights, [](const Candidate_t& a, const Candidate_t& b) {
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

    // Sun cascades first, then spot / point casters in light order; what does not fit loses its shadow.
    void planShadows(const LightingView_t& view, const Settings_t& settings, const std::vector<Candidate_t>& directional,
                     const std::vector<Candidate_t>& local, LightingFrame_t& frame) {
        const uint32_t atlasSize = m_desc.graphics != nullptr ? m_atlasSize : settings.atlasSize;
        const TileSizes_t sizes = tileSizes(settings.quality, atlasSize);
        std::vector<ShadowPlan_t> plans;
        uint32_t casters = 0;
        bool sunPlanned = false;
        for (uint32_t i = 0; i < directional.size(); ++i) {
            if (!directional[i].light.castsShadows) {
                continue;
            }
            ++casters;
            if (!sunPlanned && sizes.cascade > 0) {
                plans.push_back({.frameLight = i, .kind = EShadowViewKind::kCascade, .count = settings.cascades, .size = sizes.cascade});
                sunPlanned = true;
            }
        }
        const auto firstLocal = static_cast<uint32_t>(directional.size());
        for (uint32_t i = 0; i < local.size(); ++i) {
            if (!local[i].light.castsShadows) {
                continue;
            }
            ++casters;
            if (local[i].light.kind == ELightKind::kSpot && sizes.spot > 0) {
                plans.push_back({.frameLight = firstLocal + i, .kind = EShadowViewKind::kSpot, .count = 1, .size = sizes.spot});
            } else if (local[i].light.kind == ELightKind::kPoint && sizes.pointFace > 0) {
                plans.push_back({.frameLight = firstLocal + i, .kind = EShadowViewKind::kPointFace, .count = 6, .size = sizes.pointFace});
            }
        }

        lighting::AtlasSpace_t space = lighting::atlasSpace(atlasSize);
        uint32_t placed = 0;
        const float farPlane = std::max(view.farPlane, view.nearPlane * 2.0f);
        for (const ShadowPlan_t& plan : plans) {
            std::vector<ShadowRect_t> rects;
            if (frame.shadowViews.size() + plan.count > kLightingMaxShadows || !lighting::allocateGroup(space, plan.size, plan.count, rects)) {
                continue;
            }
            ++placed;
            VisibleLight_t& visible = frame.lights[plan.frameLight];
            visible.firstShadow = static_cast<int32_t>(frame.shadowViews.size());
            visible.shadowCount = plan.count;
            if (plan.kind == EShadowViewKind::kCascade) {
                frame.cascadeCount = plan.count;
                frame.cascadeSplits = lighting::cascadeSplits(view.nearPlane, std::min(settings.distance, farPlane), plan.count);
            }
            const LightSource_t& light =
                plan.frameLight < directional.size() ? directional[plan.frameLight].light : local[plan.frameLight - directional.size()].light;
            for (uint32_t v = 0; v < plan.count; ++v) {
                addShadowView(view, settings, plan, light, v, rects[v], atlasSize, frame);
            }
        }
        frame.droppedShadows = casters - placed;
    }

    void addShadowView(const LightingView_t& view, const Settings_t& settings, const ShadowPlan_t& plan, const LightSource_t& light,
                       uint32_t index, const ShadowRect_t& rect, uint32_t atlasSize, LightingFrame_t& frame) {
        lighting::ShadowMatrix_t matrix;
        float farDistance = 0.0f;
        if (plan.kind == EShadowViewKind::kCascade) {
            const auto corners = lighting::frustumSliceCorners(view.view, view.projection, frame.cascadeSplits[index],
                                                               frame.cascadeSplits[index + 1]);
            matrix = lighting::cascadeMatrix(corners, light.direction, rect.width, std::max(settings.distance, 50.0f));
        } else if (plan.kind == EShadowViewKind::kSpot) {
            matrix = lighting::spotShadow(light, rect.width);
            farDistance = light.range;
        } else {
            matrix = lighting::pointFaceShadow(light.position, light.range, index, rect.width);
            farDistance = light.range;
        }
        const bool ortho = plan.kind == EShadowViewKind::kCascade;
        frame.shadowViews.push_back({.light = plan.frameLight, .kind = plan.kind, .index = index, .view = matrix.view,
                                     .projection = matrix.projection, .viewProjection = matrix.viewProjection, .eye = matrix.eye,
                                     .farDistance = farDistance, .orthographic = ortho, .rect = rect,
                                     .depthBiasConstant = 1.0f * settings.bias, .depthBiasSlope = 1.5f * settings.bias});

        const float size = static_cast<float>(atlasSize);
        GpuShadow_t& gpu = m_uniforms.shadows[frame.shadowViews.size() - 1];
        gpu.atlasMatrix = lighting::atlasMatrix(matrix.viewProjection, rect, atlasSize);
        gpu.rect = {static_cast<float>(rect.x) / size, static_cast<float>(rect.y) / size, static_cast<float>(rect.x + rect.width) / size,
                    static_cast<float>(rect.y + rect.height) / size};
        if (ortho) {
            const float texelDepth = matrix.texelWorld / std::max(matrix.depthRange, 1e-3f);
            gpu.params = {0.5f * texelDepth * settings.bias, 1.5f * matrix.texelWorld * settings.bias, 0.0f, 1.0f * texelDepth * settings.bias};
        } else {
            gpu.params = {0.00005f * settings.bias, 1.5f * matrix.texelWorld * settings.bias, 1.0f, 0.0002f * settings.bias};
        }
    }

    void fillLights(const std::vector<Candidate_t>& directional, const std::vector<Candidate_t>& local, const LightingFrame_t& frame) {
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

    // Each depth slice is a job (threads.dll): it tests the lights whose depth range reaches it against the box of
    // each of its clusters. A slice writes only its own clusters, so the jobs share nothing.
    void buildClusters(const LightingView_t& view, const std::vector<Candidate_t>& local, LightingFrame_t& frame) {
        ClusterGrid_t grid;
        grid.tilesX = kMaxTiles;
        grid.tilesY = 9;
        if (view.width > 0 && view.height > 0) {
            const float rows = std::round(static_cast<float>(kMaxTiles) * static_cast<float>(view.height) / static_cast<float>(view.width));
            grid.tilesY = static_cast<uint32_t>(std::clamp(rows, 1.0f, static_cast<float>(kMaxTiles)));
        }
        grid.slices = kSlices;
        grid.nearPlane = std::max(view.nearPlane, 1e-3f);
        grid.farPlane = std::max(view.farPlane, grid.nearPlane * 2.0f);
        frame.grid = grid;

        m_ranges.assign(grid.count(), {});
        m_indices.clear();
        if (!m_clustered) {
            return;
        }
        std::vector<glm::vec4> spheres;  // view space centre + radius
        spheres.reserve(local.size());
        for (const Candidate_t& candidate : local) {
            spheres.emplace_back(glm::vec3{view.view * glm::vec4{candidate.light.position, 1.0f}}, candidate.light.range);
        }
        m_clusterLists.resize(grid.count());
        const glm::mat4& projection = view.projection;
        threading::forEach(grid.slices, [&](uint32_t slice) {
            const float zNear = lighting::sliceDepth(grid, slice);
            const float zFar = lighting::sliceDepth(grid, slice + 1);
            const uint32_t first = grid.tilesX * grid.tilesY * slice;
            std::vector<lighting::Box_t> boxes;
            boxes.reserve(grid.tilesX * grid.tilesY);
            for (uint32_t y = 0; y < grid.tilesY; ++y) {
                for (uint32_t x = 0; x < grid.tilesX; ++x) {
                    m_clusterLists[first + x + grid.tilesX * y].clear();
                    boxes.push_back(lighting::clusterBounds(grid, projection, x, y, slice));
                }
            }
            for (uint32_t i = 0; i < spheres.size(); ++i) {
                const glm::vec3 center{spheres[i]};
                const float radius = spheres[i].w;
                const float depth = -center.z;
                const float margin = radius * 0.001f + 1e-4f;  // loose: the box test below decides
                if (depth + radius + margin < zNear || depth - radius - margin > zFar) {
                    continue;
                }
                for (uint32_t tile = 0; tile < boxes.size(); ++tile) {
                    if (lighting::sphereTouchesBox(center, radius, boxes[tile])) {
                        m_clusterLists[first + tile].push_back(i);
                    }
                }
            }
        });
        for (uint32_t cluster = 0; cluster < grid.count(); ++cluster) {
            const std::vector<uint32_t>& list = m_clusterLists[cluster];
            const auto room = static_cast<uint32_t>(kMaxIndices - m_indices.size());
            const auto count = std::min(static_cast<uint32_t>(list.size()), room);
            m_ranges[cluster] = {static_cast<uint32_t>(m_indices.size()), count};
            m_indices.insert(m_indices.end(), list.begin(), list.begin() + count);
            m_frameStats.clusterOverflow += static_cast<uint32_t>(list.size()) - count;
        }
    }

    void fillUniforms(const LightingView_t& view, const glm::mat4& viewProjection, const Settings_t& settings, std::size_t directional,
                      std::size_t local, const LightingFrame_t& frame) {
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
        m_uniforms.shadowParams = {1.0f / atlas, settings.quality > 0 && !frame.shadowViews.empty() ? 1.0f : 0.0f, 0.0f, 0.0f};
        for (uint32_t c = 0; c < kLightingMaxCascades; ++c) {
            m_uniforms.cascadeSplits[static_cast<int>(c)] = c < frame.cascadeCount ? frame.cascadeSplits[c + 1] : 0.0f;
        }
    }

    LightingDesc_t m_desc;
    std::string m_lastError;
    bool m_clustered = true;

    std::vector<Slot_t> m_slots;
    std::vector<uint32_t> m_freeSlots;
    std::vector<LightSource_t> m_submitted;
    Environment_t m_environment;

    GpuTextureHandle_t m_atlas;
    EGpuFormat m_atlasFormat = EGpuFormat::kUndefined;
    uint32_t m_atlasSize = 0;
    GpuSamplerHandle_t m_sampler;
    GpuBufferHandle_t m_lightBuffer;
    uint32_t m_lightCapacity = 0;
    GpuBufferHandle_t m_clusterBuffer;
    GpuBufferHandle_t m_indexBuffer;
    std::vector<LightingBinding_t> m_bindings;

    LightingUniforms_t m_uniforms{};
    std::vector<GpuLight_t> m_gpuLights;
    std::vector<ClusterRange_t> m_ranges;
    std::vector<uint32_t> m_indices;
    std::vector<std::vector<uint32_t>> m_clusterLists;
    LightingStats_t m_frameStats;
};

ZIGZAG_EXPOSE_INTERFACE(CLighting, ILighting, kLightingInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
