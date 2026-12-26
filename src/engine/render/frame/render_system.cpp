#include "engine/render/frame/render_system.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"
#include "engine/render/draw/vertex_layouts.hpp"

#include <algorithm>
#include <utility>

namespace zigzag {
namespace {

[[nodiscard]] GpuVertexLayout_t slotVertexLayout(EDrawSlot slot, bool motion = false) {
    switch (slot) {
        case EDrawSlot::kStatic: return meshVertexLayout(EVertexLayout::kPosNormalUv, false);
        case EDrawSlot::kSkinned: return meshVertexLayout(EVertexLayout::kPosNormalUvSkin, false);
        case EDrawSlot::kInstanced: return meshVertexLayout(EVertexLayout::kPosNormalUv, true, motion);
        case EDrawSlot::kFullscreen: return {};
    }
    return {};
}

}  // namespace

CRenderSystem::~CRenderSystem() {
    shutdown();
}

bool CRenderSystem::fail(std::string message) {
    m_lastError = std::move(message);
    ZIGZAG_LOG_ERROR("render", "{}", m_lastError);
    return false;
}

// ---------------------------------------------------------------------------
// lifecycle
// ---------------------------------------------------------------------------

bool CRenderSystem::initialize(const RendererDesc_t& desc) {
    if (m_initialized) {
        return fail("the renderer is already initialized");
    }
    if (desc.graphics == nullptr || desc.shaders == nullptr || desc.materials == nullptr) {
        return fail("RendererDesc_t needs graphics, shaders and materials, initialized by the host");
    }
    m_graphics = desc.graphics;
    m_shaders = desc.shaders;
    m_materials = desc.materials;
    m_lighting = desc.lighting;
    m_visibility = desc.visibility;
    m_postfx = desc.postfx;
    m_text = desc.text;
    m_vars = desc.vars;

    const GpuCaps_t& caps = m_graphics->capabilities();
    m_depthFormat = caps.depthFormat;
    m_meshes.bind(m_graphics);
    if (!registerColorPasses()) {
        const std::string message = m_lastError;
        shutdown();
        return fail(message);
    }
    m_lines.load(*m_shaders, m_depthFormat);
    m_worldText.load(*m_graphics, *m_shaders, m_depthFormat);
    if (m_vars != nullptr) {
        m_vars->define({.name = kVarScale,
                        .description = "HDR target size per view pixel (the image is scaled to the view)",
                        .defaultValue = 1.0f,
                        .minimum = 0.25f,
                        .maximum = 2.0f});
        m_vars->define({.name = kVarInstancing,
                        .description = "draw equal (material, mesh) runs as one instanced draw",
                        .defaultValue = true});
    }
    m_caps = {.backendName = caps.backendName, .maxTextureSize = caps.maxTextureSize, .maxViews = kMaxViews,
              .depthZeroToOne = caps.depthZeroToOne};
    m_initialized = true;
    m_lastError.clear();
    return true;
}

// Frees everything the renderer made on the host's device; the modules it was given stay.
void CRenderSystem::shutdown() {
    if (m_graphics != nullptr) {
        m_meshes.destroyAll();
        m_targets.destroyAll(*m_graphics);
        m_sceneDepth.destroy(*m_graphics);
        m_cameraMotion.destroy(*m_graphics);
        m_instanceBuffer.destroy(*m_graphics);
        m_lines.destroy(*m_graphics);
        m_worldText.destroy(*m_graphics);
    }
    m_meshes.bind(nullptr);
    m_graphics = nullptr;
    m_shaders = nullptr;
    m_materials = nullptr;
    m_lighting = nullptr;
    m_visibility = nullptr;
    m_postfx = nullptr;
    m_text = nullptr;
    m_vars = nullptr;
    m_lodPicker = nullptr;
    m_passes = {};
    m_shadowFormat = EGpuFormat::kUndefined;
    m_viewDescs.clear();
    m_views.clear();
    m_items.clear();
    m_bones.clear();
    m_lodMeshes.clear();
    m_viewItems.clear();
    m_viewItemRanges.clear();
    m_instances.clear();
    m_histories.clear();
    m_drawHistory = {};
    m_previous.clear();
    m_sharedMotionReported = false;
    m_lightStageReported = false;
    m_sharedHistoryReported = false;
    for (auto& tables : m_tables) {
        for (PreparedTable_t& table : tables) {
            table = {};
        }
    }
    m_initialized = false;
}

bool CRenderSystem::registerColorPasses() {
    constexpr std::array<const char*, kDrawSlotCount> kNames{"render-color", "render-color-skinned", "render-color-instanced",
                                                            "render-color-fullscreen"};
    for (size_t slot = 0; slot < kDrawSlotCount; ++slot) {
        MaterialPassDesc_t desc{.name = kNames[slot],
                                .kind = EMaterialPass::kColor,
                                .vertexLayout = slotVertexLayout(static_cast<EDrawSlot>(slot)),
                                .colorTargetCount = 1,
                                .depthFormat = m_depthFormat};
        desc.colorFormats[0] = kHdrFormat;
        m_passes[kColor][slot] = m_materials->registerPass(desc);
        if (!m_passes[kColor][slot].valid()) {
            return fail(std::string{"could not register the material pass "} + kNames[slot] + ": " + m_materials->lastError());
        }
    }
    return true;
}

// Shadow passes follow lighting's atlas format and bias; registered again when those change.
void CRenderSystem::ensureShadowPasses(EGpuFormat format, float biasConstant, float biasSlope) {
    if (m_shadowFormat == format && m_shadowBiasConstant == biasConstant && m_shadowBiasSlope == biasSlope) {
        return;
    }
    constexpr std::array<const char*, kDrawSlotCount> kNames{"render-shadow", "render-shadow-skinned", "render-shadow-instanced", ""};
    for (size_t slot = 0; slot < slotIndex(EDrawSlot::kFullscreen); ++slot) {
        m_passes[kShadow][slot] = m_materials->registerPass({.name = kNames[slot],
                                                              .kind = EMaterialPass::kShadow,
                                                              .vertexLayout = slotVertexLayout(static_cast<EDrawSlot>(slot)),
                                                              .colorTargetCount = 0,
                                                              .depthFormat = format,
                                                              .depthBiasConstant = biasConstant,
                                                              .depthBiasSlope = biasSlope});
    }
    m_passes[kShadow][slotIndex(EDrawSlot::kFullscreen)] = {};
    m_shadowFormat = format;
    m_shadowBiasConstant = biasConstant;
    m_shadowBiasSlope = biasSlope;
}

// Registered by the first view with an effect that wants the surface.
void CRenderSystem::ensureSurfacePasses() {
    if (m_passes[kSurface][slotIndex(EDrawSlot::kStatic)].valid()) {
        return;
    }
    constexpr std::array kNames{"render-surface", "render-surface-skinned", "render-surface-instanced"};
    for (size_t slot = 0; slot < slotIndex(EDrawSlot::kFullscreen); ++slot) {
        MaterialPassDesc_t desc{.name = kNames[slot],
                                .kind = EMaterialPass::kSurface,
                                .vertexLayout = slotVertexLayout(static_cast<EDrawSlot>(slot)),
                                .colorTargetCount = 1,
                                .depthFormat = m_depthFormat};
        desc.colorFormats[0] = kSurfaceFormat;
        m_passes[kSurface][slot] = m_materials->registerPass(desc);
    }
}

// Registered by the first view with an effect that wants the motion. No depth target: the shader reads the finished depth.
void CRenderSystem::ensureMotionPasses() {
    if (m_passes[kMotion][slotIndex(EDrawSlot::kStatic)].valid()) {
        return;
    }
    constexpr std::array kNames{"render-motion", "render-motion-skinned", "render-motion-instanced"};
    for (size_t slot = 0; slot < slotIndex(EDrawSlot::kFullscreen); ++slot) {
        MaterialPassDesc_t desc{.name = kNames[slot],
                                .kind = EMaterialPass::kMotion,
                                .vertexLayout = slotVertexLayout(static_cast<EDrawSlot>(slot), true),
                                .colorTargetCount = 1};
        desc.colorFormats[0] = kMotionFormat;
        m_passes[kMotion][slot] = m_materials->registerPass(desc);
    }
}

// ---------------------------------------------------------------------------
// meshes
// ---------------------------------------------------------------------------

MeshHandle_t CRenderSystem::createMesh(const MeshDesc_t& desc) {
    std::string error;
    const MeshHandle_t handle = m_meshes.create(desc, error);
    if (!handle.valid()) {
        m_lastError = std::move(error);
    }
    return handle;
}

void CRenderSystem::destroyMesh(MeshHandle_t mesh) {
    if (m_initialized) {
        m_meshes.destroy(mesh);
    }
}

bool CRenderSystem::updateMesh(MeshHandle_t mesh, std::span<const std::byte> vertexData, std::span<const std::byte> indexData) {
    return m_meshes.update(mesh, vertexData, indexData, m_lastError);
}

// ---------------------------------------------------------------------------
// submission
// ---------------------------------------------------------------------------

void CRenderSystem::beginFrame(const FrameDesc_t& frame) {
    m_frame = frame;
    m_viewDescs.clear();
    m_items.clear();
    m_bones.clear();
    m_lodMeshes.clear();
    m_lines.clear();
    m_worldText.clear();
}

void CRenderSystem::setView(const ViewDesc_t& view) {
    if (m_initialized && m_viewDescs.size() < kMaxViews) {
        m_viewDescs.push_back(view);
    }
}

void CRenderSystem::addItem(const DrawItem_t& item) {
    if (item.layer >= kMaxRenderLayers) {
        return;
    }
    const size_t boneCount = std::min<size_t>(item.bones.size(), kMaxBones);
    const size_t lodCount = std::min<size_t>(item.lods.size(), kVisibilityMaxLods - 1);
    m_items.push_back({.mesh = item.mesh,
                       .material = item.material,
                       .transform = item.transform,
                       .visibility = item.visibility,
                       .boneOffset = static_cast<uint32_t>(m_bones.size()),
                       .boneCount = static_cast<uint32_t>(boneCount),
                       .lodOffset = static_cast<uint32_t>(m_lodMeshes.size()),
                       .lodCount = static_cast<uint32_t>(lodCount),
                       .layer = item.layer,
                       .castShadow = item.castShadow,
                       .fullscreen = item.fullscreen,
                       .motionId = item.motionId});
    m_bones.insert(m_bones.end(), item.bones.begin(), item.bones.begin() + static_cast<std::ptrdiff_t>(boneCount));
    m_lodMeshes.insert(m_lodMeshes.end(), item.lods.begin(), item.lods.begin() + static_cast<std::ptrdiff_t>(lodCount));
}

void CRenderSystem::submit(std::span<const DrawItem_t> items) {
    if (!m_initialized) {
        return;
    }
    m_items.reserve(m_items.size() + items.size());
    for (const DrawItem_t& item : items) {
        addItem(item);
    }
}

void CRenderSystem::submit(const DrawItem_t& item) {
    if (m_initialized) {
        addItem(item);
    }
}

void CRenderSystem::submitText(const WorldText_t& text) {
    if (m_initialized && m_text != nullptr) {
        m_worldText.add(*m_text, text);
    }
}

void CRenderSystem::submitDebugLine(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color) {
    if (m_initialized) {
        m_lines.add(from, to, color);
    }
}

}  // namespace zigzag
