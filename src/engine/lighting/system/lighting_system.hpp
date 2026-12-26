#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_lighting.hpp"
#include "engine/interface/i_vars.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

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

// The variables, read once per prepare().
struct LightingSettings_t {
    uint32_t lightMax = 256;
    uint32_t quality = 2;
    float distance = 60.0f;
    uint32_t cascades = 4;
    uint32_t atlasSize = 4096;
    float bias = 1.0f;
};

// A light gathered for this view.
struct LightCandidate_t {
    LightSource_t light;
    LightHandle_t handle;
    uint32_t submitted = ~0u;
    uint32_t order = 0;  // handles first (slot order), then per-frame lights (submit order)
    float distance = 0.0f;
};

// One planned shadow request: which frame light, which kind, how many views.
struct ShadowPlan_t {
    uint32_t frameLight = 0;
    EShadowViewKind kind = EShadowViewKind::kCascade;
    uint32_t count = 1;
    uint32_t size = 0;
};

// Interface: ILighting (Lighting001). Lifecycle, lights, uniforms and bindings are in lighting_system.cpp, the shadow
// views in lighting_shadows.cpp, the light clusters in lighting_clusters.cpp.
class CLighting final : public ILighting {
public:
    // No GPU calls at module exit: the device may be gone; the host calls shutdown() before it.

    bool initialize(const LightingDesc_t& desc) override;
    void shutdown() override;
    const char* lastError() const override { return m_lastError.c_str(); }

    LightHandle_t create(const LightSource_t& light) override;
    bool set(LightHandle_t handle, const LightSource_t& light) override;
    void destroy(LightHandle_t handle) override;
    std::optional<LightSource_t> get(LightHandle_t handle) const override;
    void beginFrame() override { m_submitted.clear(); }
    void submit(std::span<const LightSource_t> lights) override { m_submitted.insert(m_submitted.end(), lights.begin(), lights.end()); }

    void setEnvironment(const Environment_t& environment) override;
    const Environment_t& environment() const override { return m_environment; }

    void prepare(const LightingView_t& view, LightingFrame_t& frame) override;
    void upload() override;
    std::span<const LightingBinding_t> bindings() const override { return m_bindings; }
    std::vector<ShaderDefine_t> shaderDefines() const override;

    bool clustered() const override { return m_clustered; }
    std::span<const ClusterRange_t> clusterRanges() const override { return m_ranges; }
    std::span<const uint32_t> clusterIndices() const override { return m_indices; }
    LightingStats_t stats() const override;
    bool setScreenOcclusion(GpuTextureHandle_t image) override;

private:
    struct Slot_t {
        LightSource_t light;
        uint32_t generation = 1;
        bool alive = false;
    };

    // --- lighting_system.cpp
    const Slot_t* find(LightHandle_t handle) const;
    Slot_t* resolve(LightHandle_t handle) { return const_cast<Slot_t*>(find(handle)); }
    void fail(std::string message);
    LightingSettings_t currentSettings() const;
    bool ensureGpu(const LightingSettings_t& settings);
    void buildBindings();
    void resetFrame(LightingFrame_t& frame) const;
    void gather(const glm::mat4& viewProjection, const glm::vec3& camera, std::vector<LightCandidate_t>& directional,
                std::vector<LightCandidate_t>& local) const;
    void fillLights(const std::vector<LightCandidate_t>& directional, const std::vector<LightCandidate_t>& local,
                    const LightingFrame_t& frame);
    void fillUniforms(const LightingView_t& view, const glm::mat4& viewProjection, const LightingSettings_t& settings,
                      std::size_t directional, std::size_t local, const LightingFrame_t& frame);

    // --- lighting_shadows.cpp
    void planShadows(const LightingView_t& view, const LightingSettings_t& settings, const std::vector<LightCandidate_t>& directional,
                     const std::vector<LightCandidate_t>& local, LightingFrame_t& frame);
    void addShadowView(const LightingView_t& view, const LightingSettings_t& settings, const ShadowPlan_t& plan,
                       const LightSource_t& light, uint32_t index, const ShadowRect_t& rect, uint32_t atlasSize, LightingFrame_t& frame);

    void fillSun(LightingFrame_t& frame) const;

    // --- lighting_clusters.cpp
    void buildClusters(const LightingView_t& view, const std::vector<LightCandidate_t>& local, LightingFrame_t& frame);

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
    bool m_screenOcclusion = false;  // light_screen_occlusion at initialize()
    GpuTextureHandle_t m_white;      // these two only with it
    GpuSamplerHandle_t m_screenSampler;
    GpuTextureHandle_t m_occlusion;  // of the caller; invalid: m_white is bound

    LightingUniforms_t m_uniforms{};
    std::vector<GpuLight_t> m_gpuLights;
    std::vector<ClusterRange_t> m_ranges;
    std::vector<uint32_t> m_indices;
    std::vector<std::vector<uint32_t>> m_clusterLists;
    LightingStats_t m_frameStats;
};

inline constexpr uint32_t kLightingMaxIndices = 1u << 17;  // light index list entries
inline constexpr uint32_t kLightingMaxTiles = 16;
inline constexpr uint32_t kLightingSlices = 24;

}  // namespace zigzag
