#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

// visibility.dll interface: what can be seen. A world of bounding boxes, culled for any number of views at once
// (cameras, shadow views, 2D cameras), plus plain spatial queries for users that do not draw (network relevance on a
// dedicated server, audio, gameplay). Pure CPU on the shared thread pool; no GPU, no window.
//
// Every call takes and returns arrays (never one call per object per frame). A world is not thread-safe: call it
// from one thread; cull() spreads its views over the workers itself.

// Index + generation: the high 32 bits are the slot index, the low 32 bits the generation (never 0), so 0 is
// invalid and sorting handles sorts by slot. A removed object's handle is refused forever.
using VisibilityHandle_t = uint64_t;

inline constexpr uint32_t kVisibilityMaxLods = 8;

// Axis-aligned box in world space. 2D worlds use flat boxes (min.z == max.z).
struct Bounds_t {
    glm::vec3 min{0.0f};
    glm::vec3 max{0.0f};
};

// Bits of VisibilityObject_t::flags.
enum EVisibilityFlag : uint32_t {
    kVisibilityStatic = 0,          // the default: rarely moves; kept in a BVH that is rebuilt when a static object changes
    kVisibilityDynamic = 1u << 0,   // moves often; kept in a loose grid
    kVisibilityOccluder = 1u << 1,  // its box is solid (a wall, a building block): it may hide what is behind it
};

struct VisibilityObject_t {
    uint32_t flags = kVisibilityStatic;
    uint32_t layerMask = ~0u;  // kept by a view or query when (layerMask & theirMask) != 0
    // Distance at which LOD 1, 2, ... starts, ascending; 0 ends the list. All zero = always LOD 0.
    std::array<float, kVisibilityMaxLods - 1> lodDistances{};
    uint64_t userData = 0;  // handed back with every visible item (an entity id, an index into the caller's array)
};

// One view to cull for. Distances are from `eye` to the nearest point of an object's box.
struct VisibilityView_t {
    glm::mat4 viewProjection{1.0f};  // projection * view, depth 0..1 (glm::perspectiveRH_ZO / orthoRH_ZO)
    glm::vec3 eye{0.0f};
    float farDistance = 0.0f;  // objects farther than this are dropped; 0 = no limit (the far plane still applies)
    uint32_t layerMask = ~0u;
    float lodBias = 1.0f;     // LOD is picked at distance * lodBias (2 = coarser LODs at half the distance)
    bool occlusion = false;   // software occlusion from objects flagged kVisibilityOccluder (conservative)
};

struct VisibleItem_t {
    VisibilityHandle_t handle = 0;
    uint32_t lod = 0;
    uint64_t userData = 0;
};

struct VisibilityStats_t {
    uint32_t objects = 0;
    uint32_t staticObjects = 0;
    uint32_t dynamicObjects = 0;
    // Summed over the views of the last cull().
    uint64_t tested = 0;    // objects tested one by one (the rest were skipped by the BVH / grid)
    uint64_t visible = 0;
    uint64_t occluded = 0;  // passed every other test, hidden by an occluder
    double lastCullMs = 0.0;
};

class IVisibilityWorld {
public:
    virtual ~IVisibilityWorld() = default;

    // 0 if the bounds are invalid (min > max on an axis, or not finite).
    [[nodiscard]] virtual VisibilityHandle_t add(const Bounds_t& bounds, const VisibilityObject_t& object) = 0;
    // false: stale handle or invalid bounds (nothing changes).
    virtual bool move(VisibilityHandle_t handle, const Bounds_t& bounds) = 0;
    // false: stale handle.
    virtual bool remove(VisibilityHandle_t handle) = 0;
    [[nodiscard]] virtual bool contains(VisibilityHandle_t handle) const = 0;
    [[nodiscard]] virtual uint32_t count() const = 0;

    // results gets one array per view (resized to views.size(); old contents are replaced), each sorted by handle.
    // The views run in parallel; the result does not depend on the number of workers.
    virtual void cull(std::span<const VisibilityView_t> views, std::vector<std::vector<VisibleItem_t>>& results) = 0;

    // Queries: out is replaced by the handles whose box touches the shape and whose layer mask matches, sorted.
    virtual void inSphere(const glm::vec3& center, float radius, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) = 0;
    virtual void inBox(const Bounds_t& box, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) = 0;
    // Same frustum test as cull(), without distance, LOD or occlusion.
    virtual void inFrustum(const glm::mat4& viewProjection, uint32_t layerMask, std::vector<VisibilityHandle_t>& out) = 0;

    [[nodiscard]] virtual VisibilityStats_t stats() const = 0;
};

// One world per scene (or per server map). The factory owns the worlds; destroyWorld frees one early, otherwise
// they live until the module is unloaded.
class IVisibilityFactory {
public:
    virtual ~IVisibilityFactory() = default;
    [[nodiscard]] virtual IVisibilityWorld* createWorld() = 0;
    virtual void destroyWorld(IVisibilityWorld* world) = 0;
};

inline constexpr char kVisibilityFactoryInterface[] = "VisibilityFactory001";

}  // namespace zigzag
