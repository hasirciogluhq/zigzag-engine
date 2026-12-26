// The CPU side of CRenderSystem::endFrame.
#include "engine/render/frame/render_system.hpp"

#include "engine/interface/i_profiler.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/interface/i_visibility.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <tuple>
#include <utility>

#include <glm/matrix.hpp>

namespace zigzag {
namespace {

constexpr uint32_t kNotVisible = ~0u;  // m_cameraItems: the camera view does not show the item

constexpr std::array<EMaterialVariant, kDrawSlotCount> kSlotVariants{EMaterialVariant::kNone, EMaterialVariant::kSkinned,
                                                                     EMaterialVariant::kInstanced, EMaterialVariant::kNone};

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
            .height = view.hdrHeight,
            .jitter = view.now.jitter};
}

// Views against their targets: the rectangle, the HDR size, the camera.
void CRenderSystem::resolveViews(const std::optional<GpuFrame_t>& frame) {
    m_views.clear();
    m_storesDraws = false;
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
        const PostNeeds_t needs = m_postfx != nullptr ? m_postfx->needs(desc.postStack, view.eye) : PostNeeds_t{};
        view.wantsLight = needs.light && m_lighting != nullptr && m_lighting->setScreenOcclusion({});
        if (needs.light && !view.wantsLight && !m_lightStageReported) {
            m_lightStageReported = true;
            fail("an effect of the stage kLight is on, but the lit shaders read no occlusion: set light_screen_occlusion 1 before the start");
        }
        view.wantsSurface = view.wantsLight || hasFlag(needs.flags, EPostNeed::kSurface);
        view.wantsOpaque = hasFlag(needs.flags, EPostNeed::kOpaque);
        resolveHistory(view, needs);
        const bool motion = hasFlag(needs.flags, EPostNeed::kMotion) && view.desc.historyId != 0;
        view.wantsMotion = motion && view.historyValid;
        m_storesDraws = m_storesDraws || motion;
        m_views.push_back(std::move(view));
    }
}

// What the view drew last time, and the jitter of this frame.
void CRenderSystem::resolveHistory(View_t& view, const PostNeeds_t& needs) {
    uint32_t& id = view.desc.historyId;
    if (id != 0 && std::ranges::any_of(m_views, [id](const View_t& other) { return other.desc.historyId == id; })) {
        if (!m_sharedHistoryReported) {
            m_sharedHistoryReported = true;
            fail(std::format("setView: two views of one frame have historyId {}: only the first gets a history", id));
        }
        id = 0;
    }
    const ViewHistory_t* last = id != 0 ? m_histories.find(id) : nullptr;
    view.projection = view.desc.projection;
    view.deltaSeconds = last != nullptr && last->elapsed > 0.0f ? last->elapsed : m_frame.deltaSeconds;
    view.now = {.id = id, .size = {view.hdrWidth, view.hdrHeight}, .outputSize = {view.rect.width, view.rect.height}, .view = view.desc.view,
                .steadyProjection = view.desc.projection, .time = m_frame.timeSeconds, .frames = last != nullptr ? last->frames + 1 : 0};
    if (id != 0 && hasFlag(needs.flags, EPostNeed::kJitter)) {
        view.now.jitter = jitterOffset(view.now.frames, jitterSamplesAt(needs.jitterSamples, view.now.size, view.now.outputSize));
        view.projection = jitterProjection(view.desc.projection, view.now.jitter, view.now.size);
    }
    view.now.projection = view.projection;
    view.historyValid = last != nullptr && !view.desc.cameraCut && last->size == view.now.size && last->outputSize == view.now.outputSize;
    view.last = view.historyValid ? *last : view.now;
}

// Where the items were one frame ago. Without a view that wants to know, nothing is stored.
void CRenderSystem::storeDraws() {
    m_previous.clear();
    if (!m_storesDraws) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("render draw history");
    if (const std::optional<uint64_t> shared = m_drawHistory.store(m_items, m_bones, m_previous); shared && !m_sharedMotionReported) {
        m_sharedMotionReported = true;
        fail(std::format("submit: two draws of one frame have motionId {}: only the first moves in the motion image", *shared));
    }
    m_stats.motionBytes = m_drawHistory.bytes();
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
ViewItem_t CRenderSystem::viewItem(uint32_t index, uint32_t culledLod) const {
    const FrameItem_t& item = m_items[index];
    const uint32_t lod = m_pickedLods.empty() || m_pickedLods[index] == kLodByDistance ? culledLod : m_pickedLods[index];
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
        pickLods(index);
        selectColorItems(index);
        for (size_t s = 0; s < m_views[index].lighting.shadowViews.size(); ++s) {
            selectShadowItems(index, m_firstShadowCullView[index] + s);
        }
    }
}

// One call for all draws of the view, never one per object.
void CRenderSystem::pickLods(size_t viewIndex) {
    m_pickedLods.clear();
    if (m_lodPicker == nullptr || m_lodMeshes.empty()) {
        return;
    }
    const View_t& view = m_views[viewIndex];
    const auto asked = [&](const FrameItem_t& item) {
        return item.lodCount > 0 && !item.fullscreen && ((view.desc.layerMask >> item.layer) & 1u) != 0;
    };
    m_lodRequests.clear();
    for (const FrameItem_t& item : m_items) {
        if (asked(item)) {
            m_lodRequests.push_back({.mesh = item.mesh, .transform = &item.transform, .lodCount = item.lodCount});
        }
    }
    m_lodPicker->pick({.view = view.desc.view, .projection = view.desc.projection, .eye = view.eye}, m_lodRequests);
    m_pickedLods.assign(m_items.size(), kLodByDistance);
    size_t next = 0;
    for (size_t i = 0; i < m_items.size(); ++i) {
        if (asked(m_items[i])) {
            m_pickedLods[i] = m_lodRequests[next++].lod;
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

// An item the camera view shows casts the shadow of the mesh drawn there; any other one uses the shadow view's LOD, or
// the one picked for the camera view. Follows selectColorItems() of the same view (m_cameraItems).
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
        if ((kind != EPassKind::kColor && item.fullscreen) || (shadow && !item.castShadow)) {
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

        view.surface.clear();
        if (view.wantsSurface) {
            input.tables = tablesOf(EPassKind::kSurface);
            std::ignore = buildBatches(input, itemsOf(index), view.surface, m_instances);
        }

        view.motion.clear();
        if (view.wantsMotion) {
            input.tables = tablesOf(EPassKind::kMotion);
            input.previous = m_previous;
            std::ignore = buildBatches(input, itemsOf(index), view.motion, m_instances);
            input.previous = {};
        }

        input.tables = tablesOf(EPassKind::kShadow);
        for (size_t s = 0; s < view.lighting.shadowViews.size(); ++s) {
            input.eye = view.lighting.shadowViews[s].eye;
            std::ignore = buildBatches(input, itemsOf(m_firstShadowCullView[index] + s), view.shadows[s], m_instances);
        }
    }
}

}  // namespace zigzag
