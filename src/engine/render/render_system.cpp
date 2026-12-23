#include "engine/render/render_system.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"
#include "engine/render/vertex_layouts.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>
#include <utility>

#include <glm/matrix.hpp>

namespace zigzag {
namespace {

constexpr char kVarScale[] = "render_scale";
constexpr char kVarInstancing[] = "render_instancing";

constexpr size_t kColor = 0;
constexpr size_t kShadow = 1;

constexpr uint32_t kNotVisible = ~0u;  // m_cameraItems: the camera view does not show the item

constexpr std::array<EMaterialVariant, kDrawSlotCount> kSlotVariants{EMaterialVariant::kNone, EMaterialVariant::kSkinned,
                                                                     EMaterialVariant::kInstanced, EMaterialVariant::kNone};

[[nodiscard]] size_t slotIndex(EDrawSlot slot) {
    return static_cast<size_t>(slot);
}

[[nodiscard]] GpuVertexLayout_t slotVertexLayout(EDrawSlot slot) {
    switch (slot) {
        case EDrawSlot::kStatic: return meshVertexLayout(EVertexLayout::kPosNormalUv, false);
        case EDrawSlot::kSkinned: return meshVertexLayout(EVertexLayout::kPosNormalUvSkin, false);
        case EDrawSlot::kInstanced: return meshVertexLayout(EVertexLayout::kPosNormalUv, true);
        case EDrawSlot::kFullscreen: return {};
    }
    return {};
}

[[nodiscard]] MaterialViewBlock_t viewBlock(const glm::mat4& viewProjection, const glm::vec3& eye, float time, const Fog_t* fog,
                                            uint32_t width, uint32_t height) {
    const glm::vec2 size{static_cast<float>(std::max(width, 1u)), static_cast<float>(std::max(height, 1u))};
    MaterialViewBlock_t block{.viewProjection = viewProjection,
                              .invViewProjection = glm::inverse(viewProjection),
                              .cameraPosition = glm::vec4{eye, time},
                              .viewport = glm::vec4{size, 1.0f / size.x, 1.0f / size.y}};
    if (fog != nullptr) {
        block.fog = glm::vec4{fog->color, fog->density};
    }
    return block;
}

// Near / far planes of a perspectiveRH_ZO or orthoRH_ZO projection.
struct Planes_t {
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
    bool orthographic = false;
};

[[nodiscard]] Planes_t projectionPlanes(const glm::mat4& projection) {
    const float a = projection[2][2];
    const float b = projection[3][2];
    Planes_t planes;
    planes.orthographic = std::abs(projection[2][3]) < 1e-6f;
    if (a == 0.0f) {
        return planes;
    }
    planes.nearPlane = b / a;
    if (planes.orthographic) {
        planes.farPlane = planes.nearPlane - 1.0f / a;
    } else if (a + 1.0f != 0.0f) {
        planes.farPlane = b / (a + 1.0f);
    }
    return planes;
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
                       .fullscreen = item.fullscreen});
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

// ---------------------------------------------------------------------------
// frame: CPU side
// ---------------------------------------------------------------------------

bool CRenderSystem::instancingEnabled() const {
    return m_vars == nullptr || !m_vars->defined(kVarInstancing) || m_vars->getBool(kVarInstancing);
}

std::array<const PreparedTable_t*, kDrawSlotCount> CRenderSystem::tablesOf(EPassKind kind) const {
    const auto& tables = m_tables[static_cast<size_t>(kind)];
    return {&tables[0], &tables[1], &tables[2], &tables[3]};
}

LightingView_t CRenderSystem::lightingView(const View_t& view) const {
    return {.view = view.desc.view,
            .projection = view.desc.projection,
            .nearPlane = view.nearPlane,
            .farPlane = view.farPlane,
            .width = view.hdrWidth,
            .height = view.hdrHeight};
}

// Views against their targets: the rectangle, the HDR size, the camera.
void CRenderSystem::resolveViews(const std::optional<GpuFrame_t>& frame) {
    m_views.clear();
    float scale = 1.0f;
    if (m_vars != nullptr && m_vars->defined(kVarScale)) {
        scale = std::clamp(m_vars->getFloat(kVarScale), 0.25f, 2.0f);
    }
    for (const ViewDesc_t& desc : m_viewDescs) {
        View_t view{.desc = desc};
        uint32_t targetWidth = 0;
        uint32_t targetHeight = 0;
        if (!desc.target.valid()) {
            if (!frame) {
                continue;  // no swapchain image this frame (minimized, off-screen device)
            }
            view.target = frame->target;
            view.targetFormat = frame->format;
            view.swapchain = true;
            targetWidth = frame->width;
            targetHeight = frame->height;
        } else {
            const GpuTextureInfo_t info = m_graphics->textureInfo(desc.target);
            if (info.format == EGpuFormat::kUndefined || isDepthFormat(info.format)) {
                m_lastError = "setView: the target is not a live colour texture";
                continue;
            }
            view.target = desc.target;
            view.targetFormat = info.format;
            targetWidth = info.width;
            targetHeight = info.height;
        }
        const uint32_t x = std::min(desc.x, targetWidth);
        const uint32_t y = std::min(desc.y, targetHeight);
        const uint32_t width = desc.width == 0 ? targetWidth - x : std::min(desc.width, targetWidth - x);
        const uint32_t height = desc.height == 0 ? targetHeight - y : std::min(desc.height, targetHeight - y);
        if (width == 0 || height == 0) {
            continue;
        }
        view.rect = {.texture = view.target, .x = x, .y = y, .width = width, .height = height};
        view.wholeTarget = x == 0 && y == 0 && width == targetWidth && height == targetHeight;
        view.hdrWidth = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(width) * scale)));
        view.hdrHeight = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(height) * scale)));
        view.viewInverse = glm::inverse(desc.view);
        view.eye = glm::vec3{view.viewInverse[3]};
        const Planes_t planes = projectionPlanes(desc.projection);
        view.nearPlane = planes.nearPlane;
        view.farPlane = planes.farPlane;
        view.orthographic = planes.orthographic;
        m_views.push_back(std::move(view));
    }
}

// Every view's lights and shadow views. The last view prepared is the first one drawn; the others are prepared
// again when they are drawn (lighting keeps one view's GPU data at a time).
void CRenderSystem::prepareLighting() {
    if (m_lighting == nullptr) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("render lights");
    for (size_t index = m_views.size(); index-- > 0;) {
        m_lighting->prepare(lightingView(m_views[index]), m_views[index].lighting);
    }
    m_lastPreparedView = 0;
}

// One cull for every camera view and every shadow view of the frame.
void CRenderSystem::cullViews() {
    ZIGZAG_PROFILE_SCOPE("render cull");
    m_cullViews.clear();
    m_firstShadowCullView.clear();
    for (const View_t& view : m_views) {
        m_cullViews.push_back({.viewProjection = view.desc.projection * view.desc.view, .eye = view.eye, .layerMask = view.desc.layerMask});
    }
    for (const View_t& view : m_views) {
        m_firstShadowCullView.push_back(m_cullViews.size());
        for (const ShadowView_t& shadow : view.lighting.shadowViews) {
            m_cullViews.push_back({.viewProjection = shadow.viewProjection,
                                   .eye = shadow.eye,
                                   .farDistance = shadow.farDistance,
                                   .layerMask = view.desc.layerMask});
        }
    }
    if (m_visibility != nullptr) {
        m_visibility->cull(m_cullViews, m_culled);
    } else {
        m_culled.clear();
    }
}

std::optional<uint32_t> CRenderSystem::lodIn(const FrameItem_t& item, size_t cullView) const {
    if (item.visibility == 0 || item.fullscreen || m_visibility == nullptr || cullView >= m_culled.size()) {
        return 0;
    }
    const std::vector<VisibleItem_t>& visible = m_culled[cullView];
    const auto found = std::ranges::lower_bound(visible, item.visibility, {}, &VisibleItem_t::handle);
    if (found == visible.end() || found->handle != item.visibility) {
        return std::nullopt;
    }
    return found->lod;
}

// The item with the mesh of that LOD, or of the nearest finer one that can stand in for the base mesh.
ViewItem_t CRenderSystem::viewItem(uint32_t index, uint32_t lod) const {
    const FrameItem_t& item = m_items[index];
    const GpuMesh_t* base = item.fullscreen ? nullptr : m_meshes.find(item.mesh);
    if (base == nullptr) {
        return {.item = index};
    }
    for (uint32_t level = std::min(lod, item.lodCount); level > 0; --level) {
        const GpuMesh_t* mesh = m_meshes.find(m_lodMeshes[item.lodOffset + level - 1]);
        if (mesh != nullptr && mesh->layout == base->layout) {
            return {.mesh = mesh, .item = index, .lod = level};
        }
    }
    return {.mesh = base, .item = index};
}

std::span<const ViewItem_t> CRenderSystem::itemsOf(size_t cullView) const {
    const ItemRange_t& range = m_viewItemRanges[cullView];
    return std::span{m_viewItems}.subspan(range.first, range.count);
}

// What every camera and shadow view shows, and with which mesh.
void CRenderSystem::selectViewItems() {
    m_viewItems.clear();
    m_viewItemRanges.assign(m_cullViews.size(), {});
    for (size_t index = 0; index < m_views.size(); ++index) {
        selectColorItems(index);
        for (size_t s = 0; s < m_views[index].lighting.shadowViews.size(); ++s) {
            selectShadowItems(index, m_firstShadowCullView[index] + s);
        }
    }
}

void CRenderSystem::selectColorItems(size_t viewIndex) {
    const uint32_t layerMask = m_views[viewIndex].desc.layerMask;
    const size_t first = m_viewItems.size();
    m_cameraItems.assign(m_items.size(), kNotVisible);
    for (uint32_t i = 0; i < m_items.size(); ++i) {
        if (((layerMask >> m_items[i].layer) & 1u) == 0) {
            continue;
        }
        if (const std::optional<uint32_t> lod = lodIn(m_items[i], viewIndex)) {
            m_cameraItems[i] = static_cast<uint32_t>(m_viewItems.size());
            m_viewItems.push_back(viewItem(i, *lod));
        } else {
            ++m_stats.culled;
        }
    }
    m_viewItemRanges[viewIndex] = {.first = first, .count = m_viewItems.size() - first};
    m_stats.visible += static_cast<uint32_t>(m_viewItems.size() - first);
}

// An item the camera view shows casts the shadow of the mesh drawn there; any other one uses the shadow view's LOD.
// Follows selectColorItems() of the same view (m_cameraItems).
void CRenderSystem::selectShadowItems(size_t viewIndex, size_t cullView) {
    const uint32_t layerMask = m_views[viewIndex].desc.layerMask;
    const size_t first = m_viewItems.size();
    for (uint32_t i = 0; i < m_items.size(); ++i) {
        const FrameItem_t& item = m_items[i];
        if (!item.castShadow || item.fullscreen || ((layerMask >> item.layer) & 1u) == 0) {
            continue;
        }
        if (const std::optional<uint32_t> lod = lodIn(item, cullView)) {
            const ViewItem_t chosen = m_cameraItems[i] != kNotVisible ? m_viewItems[m_cameraItems[i]] : viewItem(i, *lod);
            m_viewItems.push_back(chosen);
        }
    }
    m_viewItemRanges[cullView] = {.first = first, .count = m_viewItems.size() - first};
}

// One IMaterials::prepare per variant for every material of the frame (never one call per object).
void CRenderSystem::prepareMaterials(EPassKind kind) {
    ZIGZAG_PROFILE_SCOPE("render materials");
    auto& tables = m_tables[static_cast<size_t>(kind)];
    for (PreparedTable_t& table : tables) {
        table.ids.clear();
        table.prepared.clear();
    }
    const bool shadow = kind == EPassKind::kShadow;
    for (const FrameItem_t& item : m_items) {
        if (shadow && (item.fullscreen || !item.castShadow)) {
            continue;
        }
        if (item.fullscreen) {
            tables[slotIndex(EDrawSlot::kFullscreen)].ids.push_back(item.material);
            continue;
        }
        const GpuMesh_t* mesh = m_meshes.find(item.mesh);
        if (mesh == nullptr) {
            continue;
        }
        // Every LOD has the base mesh's layout (viewItem), so one variant serves them all.
        const bool skinned = mesh->layout == EVertexLayout::kPosNormalUvSkin;
        tables[slotIndex(skinned ? EDrawSlot::kSkinned : EDrawSlot::kStatic)].ids.push_back(item.material);
    }
    if (instancingEnabled()) {
        addInstancedMaterials(kind, tables[slotIndex(EDrawSlot::kInstanced)].ids);
    }
    for (size_t slot = 0; slot < kDrawSlotCount; ++slot) {
        PreparedTable_t& table = tables[slot];
        const MaterialPassId_t pass = m_passes[static_cast<size_t>(kind)][slot];
        sortUnique(table.ids);
        table.prepared.assign(table.ids.size(), PreparedMaterial_t{});
        if (!table.ids.empty() && pass.valid()) {
            m_materials->prepare(table.ids, pass, kSlotVariants[slot], table.prepared);
        }
    }
}

// The instanced variant only for materials one view draws more than once with one mesh (the LOD's mesh).
void CRenderSystem::addInstancedMaterials(EPassKind kind, std::vector<MaterialId_t>& ids) {
    const bool shadow = kind == EPassKind::kShadow;
    const size_t first = shadow ? m_views.size() : 0;
    const size_t end = shadow ? m_cullViews.size() : m_views.size();
    for (size_t cullView = first; cullView < end; ++cullView) {
        m_staticDraws.clear();
        for (const ViewItem_t& visible : itemsOf(cullView)) {
            if (visible.mesh != nullptr && visible.mesh->layout == EVertexLayout::kPosNormalUv) {
                m_staticDraws.emplace_back(m_items[visible.item].material, visible.mesh);
            }
        }
        std::ranges::sort(m_staticDraws, [](const auto& a, const auto& b) {
            return std::tie(a.first.index, a.first.generation, a.second) < std::tie(b.first.index, b.first.generation, b.second);
        });
        for (size_t i = 1; i < m_staticDraws.size(); ++i) {
            if (m_staticDraws[i] == m_staticDraws[i - 1]) {
                ids.push_back(m_staticDraws[i].first);
            }
        }
    }
}

// Per view: the colour batches of the items it shows and the batches of each of its shadow views.
void CRenderSystem::buildViewBatches() {
    ZIGZAG_PROFILE_SCOPE("render batches");
    m_instances.clear();
    const bool instancing = instancingEnabled();
    for (size_t index = 0; index < m_views.size(); ++index) {
        View_t& view = m_views[index];
        view.color.clear();
        view.shadows.assign(view.lighting.shadowViews.size(), {});

        BatchInput_t input{.items = m_items, .tables = tablesOf(EPassKind::kColor), .eye = view.eye, .instancing = instancing};
        const BatchCounts_t counts = buildBatches(input, itemsOf(index), view.color, m_instances);
        m_stats.fallbacks += counts.fallbacks;
        m_stats.notDrawn += counts.notDrawn;
        m_stats.lodDraws += counts.lodDraws;

        input.tables = tablesOf(EPassKind::kShadow);
        for (size_t s = 0; s < view.lighting.shadowViews.size(); ++s) {
            input.eye = view.lighting.shadowViews[s].eye;
            std::ignore = buildBatches(input, itemsOf(m_firstShadowCullView[index] + s), view.shadows[s], m_instances);
        }
    }
}

// ---------------------------------------------------------------------------
// frame: GPU side
// ---------------------------------------------------------------------------

void CRenderSystem::recordShadows(View_t& view) {
    const LightingFrame_t& lighting = view.lighting;
    if (lighting.shadowViews.empty() || !lighting.shadowAtlas.valid()) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("render shadow pass");
    IGraphics& graphics = *m_graphics;
    graphics.beginRenderPass({.depth = {.texture = lighting.shadowAtlas, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore},
                              .debugName = "render-shadows"});
    ++m_stats.passes;
    const RecordContext_t context{.graphics = m_graphics,
                                  .items = m_items,
                                  .bones = m_bones,
                                  .instanceBuffer = m_instanceBuffer.buffer(),
                                  .stats = &m_stats,
                                  .shadow = true};
    for (size_t s = 0; s < lighting.shadowViews.size(); ++s) {
        const ShadowView_t& shadow = lighting.shadowViews[s];
        if (shadow.rect.width == 0 || shadow.rect.height == 0) {
            continue;
        }
        graphics.setViewport({.x = static_cast<float>(shadow.rect.x),
                              .y = static_cast<float>(shadow.rect.y),
                              .width = static_cast<float>(shadow.rect.width),
                              .height = static_cast<float>(shadow.rect.height)});
        graphics.setScissor({.x = static_cast<int32_t>(shadow.rect.x),
                             .y = static_cast<int32_t>(shadow.rect.y),
                             .width = shadow.rect.width,
                             .height = shadow.rect.height});
        const MaterialViewBlock_t block = viewBlock(shadow.viewProjection, shadow.eye, m_frame.timeSeconds, nullptr, shadow.rect.width,
                                                    shadow.rect.height);
        graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
        graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);
        recordBatches(context, view.shadows[s]);
        ++m_stats.shadowViews;
    }
    graphics.endRenderPass();
}

void CRenderSystem::recordView(View_t& view, size_t index) {
    ZIGZAG_PROFILE_SCOPE("render view");
    IGraphics& graphics = *m_graphics;
    if (m_lighting != nullptr) {
        if (index != m_lastPreparedView) {
            m_lighting->prepare(lightingView(view), view.lighting);
            m_lastPreparedView = index;
        }
        recordShadows(view);
        m_lighting->upload();
    }

    const GpuTextureHandle_t hdr = m_targets.acquire(graphics, ETargetUse::kHdr, view.hdrWidth, view.hdrHeight, kHdrFormat);
    const GpuTextureHandle_t depth = m_targets.acquire(graphics, ETargetUse::kDepth, view.hdrWidth, view.hdrHeight, m_depthFormat);
    if (!hdr.valid() || !depth.valid()) {
        fail(std::string{"could not create the view's targets: "} + graphics.lastError());
        return;
    }
    GpuRenderPassDesc_t pass{.colorCount = 1,
                             .depth = {.texture = depth, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore},
                             .debugName = "render-color"};
    pass.colors[0] = {.texture = hdr, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore, .clearColor = view.desc.clearColor};
    graphics.beginRenderPass(pass);
    ++m_stats.passes;

    const MaterialViewBlock_t block = viewBlock(view.desc.projection * view.desc.view, view.eye, m_frame.timeSeconds,
                                                m_lighting != nullptr ? &view.lighting.fog : nullptr, view.hdrWidth, view.hdrHeight);
    graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
    graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);

    const RecordContext_t context{.graphics = m_graphics,
                                  .items = m_items,
                                  .bones = m_bones,
                                  .instanceBuffer = m_instanceBuffer.buffer(),
                                  .lighting = m_lighting != nullptr ? m_lighting->bindings() : std::span<const LightingBinding_t>{},
                                  .stats = &m_stats};
    // Queues in order; world-space text and debug lines after the transparent queue, the overlay queue last.
    const auto overlay = std::ranges::partition_point(view.color, [](const Batch_t& batch) { return batch.queue < EMaterialQueue::kOverlay; });
    recordBatches(context, std::span{view.color.begin(), overlay});
    m_worldText.draw(graphics, view.viewInverse, view.desc.layerMask, m_stats);
    m_lines.draw(graphics, m_stats);
    recordBatches(context, std::span{overlay, view.color.end()});
    graphics.endRenderPass();

    resolveOutput(view, hdr, depth);
}

// postfx finishes the HDR image into the view's rectangle (through a pooled image when the view covers only part of
// its target); without postfx the HDR image is blitted there as it is.
void CRenderSystem::resolveOutput(View_t& view, GpuTextureHandle_t hdr, GpuTextureHandle_t depth) {
    ZIGZAG_PROFILE_SCOPE("render post effects");
    IGraphics& graphics = *m_graphics;
    if (m_postfx == nullptr) {
        graphics.blitTexture({.texture = hdr}, view.rect, EGpuFilter::kLinear);
        return;
    }
    PostRenderDesc_t post{.stack = view.desc.postStack,
                          .input = hdr,
                          .depth = depth,
                          .time = m_frame.timeSeconds,
                          .camera = {.position = view.eye, .nearPlane = view.nearPlane, .farPlane = view.farPlane,
                                     .orthographic = view.orthographic}};
    if (view.wholeTarget) {
        post.output = view.swapchain ? GpuTextureHandle_t{} : view.target;
        post.encodeSrgb = !view.swapchain && view.desc.encodeSrgb;
        m_postfx->render(post);
        return;
    }
    const GpuTextureHandle_t output = m_targets.acquire(graphics, ETargetUse::kOutput, view.rect.width, view.rect.height, view.targetFormat);
    if (!output.valid()) {
        fail(std::string{"could not create the view's output image: "} + graphics.lastError());
        return;
    }
    post.output = output;
    // The intermediate has the target's format: encode like the swapchain would, or as the view asks.
    post.encodeSrgb = view.swapchain ? !isSrgbFormat(view.targetFormat) : view.desc.encodeSrgb;
    m_postfx->render(post);
    graphics.blitTexture({.texture = output}, view.rect, EGpuFilter::kNearest);
}

void CRenderSystem::endFrame() {
    if (!m_initialized) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("render frame");
    m_stats = {};
    m_stats.submitted = static_cast<uint32_t>(m_items.size());
    m_stats.meshes = m_meshes.count();
    m_stats.debugLines = m_lines.lineCount();
    m_stats.textGlyphs = m_worldText.glyphCount();

    // A frame the host began is drawn into and left open (others draw on top, the host presents).
    const bool wantsSwapchain = std::ranges::any_of(m_viewDescs, [](const ViewDesc_t& view) { return !view.target.valid(); });
    const std::optional<GpuFrame_t> hostFrame = m_graphics->currentFrame();
    std::optional<GpuFrame_t> frame = hostFrame;
    bool began = false;
    if (!frame && wantsSwapchain) {
        frame = m_graphics->beginFrame();
        began = frame.has_value();
    }

    resolveViews(frame);
    if (!m_views.empty()) {
        prepareLighting();
        cullViews();
        selectViewItems();
        prepareMaterials(EPassKind::kColor);
        const auto withShadows = std::ranges::find_if(m_views, [](const View_t& view) { return !view.lighting.shadowViews.empty(); });
        if (withShadows != m_views.end()) {
            const ShadowView_t& first = withShadows->lighting.shadowViews.front();
            ensureShadowPasses(withShadows->lighting.shadowAtlasFormat, first.depthBiasConstant, first.depthBiasSlope);
            prepareMaterials(EPassKind::kShadow);
        }
        buildViewBatches();

        // One upload for the whole frame, before any render pass.
        if (!m_instanceBuffer.upload(*m_graphics, std::as_bytes(std::span{m_instances}), "render-instances")) {
            m_lastError = std::string{"could not create the instance buffer: "} + m_graphics->lastError();
        }
        m_lines.upload(*m_graphics, *m_shaders, m_lastError);
        m_worldText.upload(*m_graphics, *m_shaders, m_text, m_lastError);

        for (size_t index = 0; index < m_views.size(); ++index) {
            recordView(m_views[index], index);
        }
    }
    m_stats.views = static_cast<uint32_t>(m_views.size());
    ZIGZAG_PROFILE_COUNTER("render draw calls", m_stats.drawCalls);
    ZIGZAG_PROFILE_COUNTER("render triangles", m_stats.triangles);

    if (began) {
        m_graphics->endFrame();
    } else if (!hostFrame && !m_views.empty()) {
        m_graphics->submit();  // off-screen views only
    }
    m_targets.endFrame(*m_graphics);

    m_viewDescs.clear();
    m_items.clear();
    m_bones.clear();
    m_lodMeshes.clear();
    m_lines.clear();
    m_worldText.clear();
}

}  // namespace zigzag
