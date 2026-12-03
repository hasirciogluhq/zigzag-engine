#include "engine/visibility/visibility_world.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/visibility/occlusion.hpp"

#include <chrono>
#include <cmath>
#include <utility>

namespace zigzag {

namespace {

using visibility::Frustum_t;

// Grid cell edge in world units. Objects go to the cell of their centre; a cell's bounds grow to hold its members,
// so a big object in a small cell is still found.
constexpr float kCellSize = 32.0f;

uint64_t cellKey(const Bounds_t& bounds) {
    const glm::vec3 center = (bounds.min + bounds.max) * 0.5f;
    // 21 bits per axis; far-apart cells may share a key, which only makes that cell's bounds larger.
    const auto axis = [](float value) {
        return static_cast<uint64_t>(static_cast<int64_t>(std::floor(value / kCellSize))) & 0x1FFFFFu;
    };
    return (axis(center.x) << 42) | (axis(center.y) << 21) | axis(center.z);
}

uint32_t lodFor(const VisibilityView_t& view, const Bounds_t& bounds, const VisibilityObject_t& desc) {
    const float distance = visibility::distanceToBox(view.eye, bounds) * view.lodBias;
    uint32_t lod = 0;
    for (const float start : desc.lodDistances) {
        if (start <= 0.0f || distance < start) {
            break;
        }
        ++lod;
    }
    return lod;
}

}  // namespace

VisibilityHandle_t CVisibilityWorld::add(const Bounds_t& bounds, const VisibilityObject_t& object) {
    if (!visibility::validBounds(bounds)) {
        ZIGZAG_LOG_WARN("visibility", "add: invalid bounds ignored");
        return 0;
    }
    uint32_t index = 0;
    if (!m_free.empty()) {
        index = m_free.back();
        m_free.pop_back();
    } else {
        index = static_cast<uint32_t>(m_objects.size());
        m_objects.emplace_back();
    }
    Object_t& slot = m_objects[index];
    slot.bounds = bounds;
    slot.desc = object;
    slot.alive = true;
    ++m_count;
    if (isDynamic(slot)) {
        ++m_dynamicCount;
        insertIntoCell(index);
    } else {
        m_staticDirty = true;
    }
    return handleOf(index);
}

bool CVisibilityWorld::move(VisibilityHandle_t handle, const Bounds_t& bounds) {
    Object_t* object = find(handle);
    if (object == nullptr || !visibility::validBounds(bounds)) {
        return false;
    }
    const auto index = static_cast<uint32_t>(handle >> 32);
    if (!isDynamic(*object)) {
        object->bounds = bounds;
        m_staticDirty = true;
        return true;
    }
    if (cellKey(bounds) == object->cell) {
        object->bounds = bounds;
        m_cells[object->cell].dirty = true;
        return true;
    }
    removeFromCell(index);
    object->bounds = bounds;
    insertIntoCell(index);
    return true;
}

bool CVisibilityWorld::remove(VisibilityHandle_t handle) {
    Object_t* object = find(handle);
    if (object == nullptr) {
        return false;
    }
    const auto index = static_cast<uint32_t>(handle >> 32);
    if (isDynamic(*object)) {
        removeFromCell(index);
        --m_dynamicCount;
    } else {
        m_staticDirty = true;
    }
    object->alive = false;
    ++object->generation;
    if (object->generation == 0) {
        object->generation = 1;
    }
    m_free.push_back(index);
    --m_count;
    return true;
}

bool CVisibilityWorld::contains(VisibilityHandle_t handle) const {
    return find(handle) != nullptr;
}

uint32_t CVisibilityWorld::count() const {
    return m_count;
}

void CVisibilityWorld::cull(std::span<const VisibilityView_t> views, std::vector<std::vector<VisibleItem_t>>& results) {
    const auto start = std::chrono::steady_clock::now();
    prepare();
    results.resize(views.size());
    std::vector<ViewCounts_t> counts(views.size());
    threading::forEach(static_cast<uint32_t>(views.size()), [&](uint32_t i) { cullView(views[i], results[i], counts[i]); });

    m_lastCull = VisibilityStats_t{};
    for (const ViewCounts_t& view : counts) {
        m_lastCull.tested += view.tested;
        m_lastCull.visible += view.visible;
        m_lastCull.occluded += view.occluded;
    }
    m_lastCull.lastCullMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void CVisibilityWorld::inSphere(const glm::vec3& center, float radius, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) {
    collect([&](const Bounds_t& bounds, uint32_t mask) {
        return (mask & layerMask) != 0 && visibility::distanceToBox(center, bounds) <= radius;
    }, out);
}

void CVisibilityWorld::inBox(const Bounds_t& box, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) {
    collect([&](const Bounds_t& bounds, uint32_t mask) { return (mask & layerMask) != 0 && visibility::boxesOverlap(box, bounds); },
            out);
}

void CVisibilityWorld::inFrustum(const glm::mat4& viewProjection, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) {
    const Frustum_t frustum = visibility::makeFrustum(viewProjection);
    collect([&](const Bounds_t& bounds, uint32_t mask) {
        return (mask & layerMask) != 0 && visibility::boxInFrustum(frustum, bounds);
    }, out);
}

VisibilityStats_t CVisibilityWorld::stats() const {
    VisibilityStats_t stats = m_lastCull;
    stats.objects = m_count;
    stats.dynamicObjects = m_dynamicCount;
    stats.staticObjects = m_count - m_dynamicCount;
    return stats;
}

CVisibilityWorld::Object_t* CVisibilityWorld::find(VisibilityHandle_t handle) {
    return const_cast<Object_t*>(std::as_const(*this).find(handle));
}

const CVisibilityWorld::Object_t* CVisibilityWorld::find(VisibilityHandle_t handle) const {
    const auto index = static_cast<size_t>(handle >> 32);
    const auto generation = static_cast<uint32_t>(handle & 0xFFFFFFFFu);
    if (index >= m_objects.size()) {
        return nullptr;
    }
    const Object_t& object = m_objects[index];
    return object.alive && object.generation == generation ? &object : nullptr;
}

bool CVisibilityWorld::isDynamic(const Object_t& object) {
    return (object.desc.flags & kVisibilityDynamic) != 0;
}

VisibilityHandle_t CVisibilityWorld::handleOf(uint32_t index) const {
    return (static_cast<uint64_t>(index) << 32) | m_objects[index].generation;
}

void CVisibilityWorld::insertIntoCell(uint32_t index) {
    Object_t& object = m_objects[index];
    object.cell = cellKey(object.bounds);
    Cell_t& cell = m_cells[object.cell];
    cell.objects.push_back(index);
    cell.dirty = true;
}

void CVisibilityWorld::removeFromCell(uint32_t index) {
    const auto it = m_cells.find(m_objects[index].cell);
    if (it == m_cells.end()) {
        return;
    }
    std::erase(it->second.objects, index);
    if (it->second.objects.empty()) {
        m_cells.erase(it);
    } else {
        it->second.dirty = true;
    }
}

void CVisibilityWorld::prepare() {
    if (m_staticDirty) {
        std::vector<visibility::BvhItem_t> items;
        items.reserve(m_count - m_dynamicCount);
        for (uint32_t i = 0; i < m_objects.size(); ++i) {
            const Object_t& object = m_objects[i];
            if (object.alive && !isDynamic(object)) {
                items.push_back(visibility::BvhItem_t{object.bounds, object.desc.layerMask, i});
            }
        }
        visibility::build(m_bvh, std::move(items));
        m_staticDirty = false;
    }
    for (auto& [key, cell] : m_cells) {
        if (!cell.dirty) {
            continue;
        }
        cell.bounds = visibility::emptyBounds();
        cell.layerMask = 0;
        for (const uint32_t index : cell.objects) {
            cell.bounds = visibility::merge(cell.bounds, m_objects[index].bounds);
            cell.layerMask |= m_objects[index].desc.layerMask;
        }
        cell.dirty = false;
    }
}

void CVisibilityWorld::cullView(const VisibilityView_t& view, std::vector<VisibleItem_t>& out, ViewCounts_t& counts) const {
    out.clear();
    const Frustum_t frustum = visibility::makeFrustum(view.viewProjection);
    const auto passes = [&](const Bounds_t& bounds, uint32_t layerMask) {
        if ((layerMask & view.layerMask) == 0) {
            return false;
        }
        if (view.farDistance > 0.0f && visibility::distanceToBox(view.eye, bounds) > view.farDistance) {
            return false;
        }
        return visibility::boxInFrustum(frustum, bounds);
    };

    std::vector<uint32_t> candidates;
    forEachCandidate(passes, [&](uint32_t index) {
        ++counts.tested;
        const Object_t& object = m_objects[index];
        if (passes(object.bounds, object.desc.layerMask)) {
            candidates.push_back(index);
        }
    });
    std::ranges::sort(candidates);  // slot order = handle order, whatever the structures' order

    visibility::OcclusionBuffer_t occlusion;
    if (view.occlusion) {
        visibility::clearOcclusion(occlusion, view.viewProjection);
        for (const uint32_t index : candidates) {
            if ((m_objects[index].desc.flags & kVisibilityOccluder) != 0) {
                visibility::drawOccluder(occlusion, m_objects[index].bounds);
            }
        }
    }

    out.reserve(candidates.size());
    for (const uint32_t index : candidates) {
        const Object_t& object = m_objects[index];
        if (view.occlusion && visibility::isOccluded(occlusion, object.bounds)) {
            ++counts.occluded;
            continue;
        }
        out.push_back(VisibleItem_t{handleOf(index), lodFor(view, object.bounds, object.desc), object.desc.userData});
    }
    counts.visible = out.size();
}

}  // namespace zigzag
