#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

namespace zigzag {

// world.dll interface: entities, transform hierarchy, names / tags / user data, pawn / controller.
// What an entity *is* (health, input, AI) stays the game's: the engine keeps handles and links only.
// See docs/world.md.

// An entity handle: index + generation in 32 bits. A handle to a destroyed entity stays refused, even when its
// index is reused. 0 is never a valid handle.
using EntityId_t = uint32_t;
inline constexpr EntityId_t kInvalidEntity = 0;

// Local transform relative to the parent. 2D: translation.z as the layer (or 0), rotation around Z
// (glm::angleAxis(angle, glm::vec3{0, 0, 1})), scale.z = 1.
struct Transform_t {
    glm::vec3 translation{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
};

// destroy(): what happens to the children.
enum class EDestroyChildren : uint8_t {
    kDestroy,  // the whole subtree is destroyed
    kRelease,  // children become roots and keep their world transform
};

// setParent(): what is kept when the parent changes.
enum class EReparent : uint8_t {
    kKeepWorld,  // the entity stays where it is; its local transform is recomputed
    kKeepLocal,  // the local transform stays; the entity moves with its new parent
};

enum class EWorldEvent : uint8_t {
    kCreated,        // entity
    kDestroyed,      // entity (the handle is already stale when the event is read)
    kParentChanged,  // entity, other = new parent (kInvalidEntity: now a root)
    kPossessed,      // entity = pawn, other = controller now driving it
    kReleased,       // entity = pawn, other = controller that stopped driving it
};

struct WorldEvent_t {
    EWorldEvent type = EWorldEvent::kCreated;
    EntityId_t entity = kInvalidEntity;
    EntityId_t other = kInvalidEntity;
};

// One world. Not thread-safe: call it from one thread. Calls on a dead or invalid handle do nothing and getters
// return the default value.
class IWorld {
public:
    virtual ~IWorld() = default;

    // --- Entities ---
    [[nodiscard]] virtual EntityId_t create() = 0;
    // Clears every link first (possession, view targets, parent), then destroys. False if the handle is dead.
    virtual bool destroy(EntityId_t entity, EDestroyChildren children) = 0;
    [[nodiscard]] virtual bool alive(EntityId_t entity) const = 0;
    [[nodiscard]] virtual uint32_t count() const = 0;

    // --- Per entity data (the engine never reads it) ---
    virtual void setName(EntityId_t entity, std::string_view name) = 0;
    [[nodiscard]] virtual std::string name(EntityId_t entity) const = 0;
    virtual void setTags(EntityId_t entity, uint64_t tags) = 0;  // a bit mask of the game's tags
    [[nodiscard]] virtual uint64_t tags(EntityId_t entity) const = 0;
    virtual void setUserData(EntityId_t entity, uint64_t data) = 0;  // e.g. the key of the game's own ECS entity
    [[nodiscard]] virtual uint64_t userData(EntityId_t entity) const = 0;
    virtual void setEnabled(EntityId_t entity, bool enabled) = 0;  // new entities are enabled
    [[nodiscard]] virtual bool enabled(EntityId_t entity) const = 0;

    // --- Transform hierarchy ---
    // parent = kInvalidEntity makes the entity a root. False for a dead handle or a cycle (parent inside the subtree).
    virtual bool setParent(EntityId_t child, EntityId_t parent, EReparent mode) = 0;
    [[nodiscard]] virtual EntityId_t parent(EntityId_t entity) const = 0;
    [[nodiscard]] virtual std::vector<EntityId_t> children(EntityId_t entity) const = 0;  // in the order attached
    virtual void setLocal(EntityId_t entity, const Transform_t& local) = 0;
    [[nodiscard]] virtual Transform_t local(EntityId_t entity) const = 0;
    // parent's world * local. Cached; only subtrees whose local transform or parent changed are recomputed.
    [[nodiscard]] virtual glm::mat4 world(EntityId_t entity) = 0;

    // --- Control: pawn (what is controlled) and controller (what controls it) ---
    // Marks an entity as a pawn (does nothing if it already is one).
    virtual bool makePawn(EntityId_t entity) = 0;
    // A new entity that is a controller. protectsPawn: no other controller can take over its pawn.
    [[nodiscard]] virtual EntityId_t createController(bool protectsPawn) = 0;
    // The controller drives the pawn, after releasing its old pawn and its view target. A pawn driven by another
    // controller is taken over (that controller is remembered as displaced); false if that controller protects it.
    virtual bool possess(EntityId_t controller, EntityId_t pawn) = 0;
    // Releases the pawn. If its displaced controller is still free, the pawn returns to it.
    virtual void unpossess(EntityId_t controller) = 0;
    [[nodiscard]] virtual EntityId_t pawnOf(EntityId_t controller) const = 0;
    [[nodiscard]] virtual EntityId_t controllerOf(EntityId_t pawn) const = 0;
    // Spectate: the controller watches a pawn without driving it. False if target is not a pawn.
    virtual bool setViewTarget(EntityId_t controller, EntityId_t target) = 0;
    virtual void clearViewTarget(EntityId_t controller) = 0;
    // The watched pawn if it is still alive, otherwise the controller's own pawn.
    [[nodiscard]] virtual EntityId_t viewTarget(EntityId_t controller) const = 0;

    // --- Queries (no particular order) ---
    [[nodiscard]] virtual std::vector<EntityId_t> byTag(uint64_t mask) const = 0;  // entities with any of the bits
    [[nodiscard]] virtual std::vector<EntityId_t> byName(std::string_view name) const = 0;
    [[nodiscard]] virtual std::vector<EntityId_t> all() const = 0;

    // --- Events, oldest first. Poll until empty every frame: they are kept until read. ---
    [[nodiscard]] virtual std::optional<WorldEvent_t> nextEvent() = 0;
};

// Worlds are created per user: a client and a server each have their own. The factory owns them; destroyWorld
// frees one, the rest go when the module exits.
class IWorldFactory {
public:
    virtual ~IWorldFactory() = default;
    [[nodiscard]] virtual IWorld* createWorld() = 0;
    virtual void destroyWorld(IWorld* world) = 0;
};

inline constexpr char kWorldFactoryInterface[] = "WorldFactory001";

}  // namespace zigzag
