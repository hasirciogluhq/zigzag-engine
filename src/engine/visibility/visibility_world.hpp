#pragma once

#include "engine/interface/i_visibility.hpp"
#include "engine/visibility/spatial.hpp"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zigzag {

// Interface: IVisibilityWorld. Objects live in slots (handle = slot index + generation). Static objects sit in a
// BVH rebuilt before the next cull / query after any static change; dynamic ones in a loose grid keyed by the cell
// of their centre, each cell keeping the union of its members' boxes.
class CVisibilityWorld final : public IVisibilityWorld {
public:
    [[nodiscard]] VisibilityHandle_t add(const Bounds_t& bounds, const VisibilityObject_t& object) override;
    bool move(VisibilityHandle_t handle, const Bounds_t& bounds) override;
    bool remove(VisibilityHandle_t handle) override;
    [[nodiscard]] bool contains(VisibilityHandle_t handle) const override;
    [[nodiscard]] uint32_t count() const override;

    void cull(std::span<const VisibilityView_t> views, std::vector<std::vector<VisibleItem_t>>& results) override;

    void inSphere(const glm::vec3& center, float radius, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) override;
    void inBox(const Bounds_t& box, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) override;
    void inFrustum(const glm::mat4& viewProjection, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) override;

    [[nodiscard]] VisibilityStats_t stats() const override;

private:
    struct Object_t {
        Bounds_t bounds;
        VisibilityObject_t desc;
        uint32_t generation = 1;
        bool alive = false;
        uint64_t cell = 0;  // dynamic objects: their grid cell
    };

    struct Cell_t {
        std::vector<uint32_t> objects;
        Bounds_t bounds;
        uint32_t layerMask = 0;
        bool dirty = true;
    };

    struct ViewCounts_t {
        uint64_t tested = 0;
        uint64_t visible = 0;
        uint64_t occluded = 0;
    };

    [[nodiscard]] Object_t* find(VisibilityHandle_t handle);
    [[nodiscard]] const Object_t* find(VisibilityHandle_t handle) const;
    [[nodiscard]] static bool isDynamic(const Object_t& object);
    [[nodiscard]] VisibilityHandle_t handleOf(uint32_t index) const;
    void insertIntoCell(uint32_t index);
    void removeFromCell(uint32_t index);
    // Rebuilds the BVH and the dirty cells' bounds; called before any cull / query.
    void prepare();
    void cullView(const VisibilityView_t& view, std::vector<VisibleItem_t>& out, ViewCounts_t& counts) const;

    // visit(index) for every object in a BVH leaf / grid cell whose bounds pass test(bounds, layerMask).
    template <typename Test, typename Visit>
    void forEachCandidate(const Test& test, const Visit& visit) const {
        visibility::query(m_bvh, test, visit);
        for (const auto& [key, cell] : m_cells) {
            if (test(cell.bounds, cell.layerMask)) {
                for (const uint32_t index : cell.objects) {
                    visit(index);
                }
            }
        }
    }

    // Every object whose own box passes test, sorted by handle.
    template <typename Test>
    void collect(const Test& test, std::vector<VisibilityHandle_t>& out) {
        prepare();
        out.clear();
        forEachCandidate(test, [&](uint32_t index) {
            const Object_t& object = m_objects[index];
            if (test(object.bounds, object.desc.layerMask)) {
                out.push_back(handleOf(index));
            }
        });
        std::ranges::sort(out);
    }

    std::vector<Object_t> m_objects;
    std::vector<uint32_t> m_free;
    uint32_t m_count = 0;
    uint32_t m_dynamicCount = 0;

    visibility::Bvh_t m_bvh;
    bool m_staticDirty = false;
    std::unordered_map<uint64_t, Cell_t> m_cells;

    VisibilityStats_t m_lastCull;
};

}  // namespace zigzag
