#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_world.hpp"

#include <algorithm>
#include <deque>
#include <memory>

#include <entt/entity/registry.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

// world.dll: IWorld on EnTT. EnTT never leaves this file; handles cross the interface as EntityId_t.
namespace zigzag {
namespace {

// Every entity has one.
struct Node_t {
    std::string name;
    uint64_t tags = 0;
    uint64_t userData = 0;
    bool enabled = true;
    entt::entity parent = entt::null;
    std::vector<entt::entity> children;
    Transform_t local;
    glm::mat4 world{1.0f};
    // Invariant: a dirty node's whole subtree is dirty, so marking can stop at a node that already is.
    bool dirty = true;
};

// The control rules are today's (formerly control::): see IWorld.
struct Pawn_t {
    entt::entity controller = entt::null;
    entt::entity displaced = entt::null;  // controller displaced by a takeover; on unpossess the pawn returns to it
};

struct Controller_t {
    entt::entity pawn = entt::null;
    entt::entity viewTarget = entt::null;  // watched pawn (if empty, the controller's own pawn is watched)
    bool protectsPawn = false;
};

// Handle = EnTT identifier + 1, so EnTT's null (all bits set) becomes 0 and 0 becomes null.
[[nodiscard]] entt::entity toEntt(EntityId_t id) {
    return static_cast<entt::entity>(id - 1u);
}

[[nodiscard]] EntityId_t toId(entt::entity entity) {
    return entity == entt::null ? kInvalidEntity : static_cast<EntityId_t>(entity) + 1u;
}

[[nodiscard]] glm::mat4 toMatrix(const Transform_t& t) {
    return glm::translate(glm::mat4{1.0f}, t.translation) * glm::mat4_cast(t.rotation) *
           glm::scale(glm::mat4{1.0f}, t.scale);
}

// Translation, rotation, scale from a matrix without shear (a negative determinant flips X).
[[nodiscard]] Transform_t toTransform(const glm::mat4& m) {
    Transform_t t;
    t.translation = glm::vec3{m[3]};
    t.scale = {glm::length(glm::vec3{m[0]}), glm::length(glm::vec3{m[1]}), glm::length(glm::vec3{m[2]})};
    if (glm::determinant(glm::mat3{m}) < 0.0f) {
        t.scale.x = -t.scale.x;
    }
    if (t.scale.x == 0.0f || t.scale.y == 0.0f || t.scale.z == 0.0f) {
        return t;  // degenerate: no rotation can be recovered
    }
    const glm::mat3 rotation{glm::vec3{m[0]} / t.scale.x, glm::vec3{m[1]} / t.scale.y, glm::vec3{m[2]} / t.scale.z};
    t.rotation = glm::normalize(glm::quat_cast(rotation));
    return t;
}

class CWorld final : public IWorld {
public:
    CWorld() {
        // Make the storages exist so const views and lookups always have one.
        static_cast<void>(m_registry.storage<Node_t>());
        static_cast<void>(m_registry.storage<Pawn_t>());
        static_cast<void>(m_registry.storage<Controller_t>());
    }

    // --- Entities ---

    EntityId_t create() override {
        const entt::entity entity = m_registry.create();
        m_registry.emplace<Node_t>(entity);
        push(EWorldEvent::kCreated, entity, entt::null);
        return toId(entity);
    }

    bool destroy(EntityId_t id, EDestroyChildren mode) override {
        const entt::entity entity = toEntt(id);
        if (!m_registry.valid(entity)) {
            return false;
        }
        destroyEntity(entity, mode);
        return true;
    }

    bool alive(EntityId_t id) const override { return m_registry.valid(toEntt(id)); }

    uint32_t count() const override { return static_cast<uint32_t>(m_registry.view<Node_t>().size()); }

    // --- Per entity data ---

    void setName(EntityId_t id, std::string_view name) override {
        if (Node_t* n = node(id)) {
            n->name = name;
        }
    }

    std::string name(EntityId_t id) const override {
        const Node_t* n = node(id);
        return n != nullptr ? n->name : std::string{};
    }

    void setTags(EntityId_t id, uint64_t tags) override {
        if (Node_t* n = node(id)) {
            n->tags = tags;
        }
    }

    uint64_t tags(EntityId_t id) const override {
        const Node_t* n = node(id);
        return n != nullptr ? n->tags : 0;
    }

    void setUserData(EntityId_t id, uint64_t data) override {
        if (Node_t* n = node(id)) {
            n->userData = data;
        }
    }

    uint64_t userData(EntityId_t id) const override {
        const Node_t* n = node(id);
        return n != nullptr ? n->userData : 0;
    }

    void setEnabled(EntityId_t id, bool enabled) override {
        if (Node_t* n = node(id)) {
            n->enabled = enabled;
        }
    }

    bool enabled(EntityId_t id) const override {
        const Node_t* n = node(id);
        return n != nullptr && n->enabled;
    }

    // --- Transform hierarchy ---

    bool setParent(EntityId_t childId, EntityId_t parentId, EReparent mode) override {
        const entt::entity child = toEntt(childId);
        const entt::entity parent = toEntt(parentId);
        if (!m_registry.valid(child) || (parent != entt::null && !m_registry.valid(parent))) {
            return false;
        }
        if (isInSubtree(parent, child)) {
            ZIGZAG_LOG_WARN("world", "setParent refused: entity {} is inside the subtree of {}", parentId, childId);
            return false;
        }
        reparent(child, parent, mode);
        return true;
    }

    EntityId_t parent(EntityId_t id) const override {
        const Node_t* n = node(id);
        return n != nullptr ? toId(n->parent) : kInvalidEntity;
    }

    std::vector<EntityId_t> children(EntityId_t id) const override {
        std::vector<EntityId_t> result;
        if (const Node_t* n = node(id)) {
            for (const entt::entity child : n->children) {
                result.push_back(toId(child));
            }
        }
        return result;
    }

    void setLocal(EntityId_t id, const Transform_t& local) override {
        const entt::entity entity = toEntt(id);
        if (!m_registry.valid(entity)) {
            return;
        }
        m_registry.get<Node_t>(entity).local = local;
        markDirty(entity);
    }

    Transform_t local(EntityId_t id) const override {
        const Node_t* n = node(id);
        return n != nullptr ? n->local : Transform_t{};
    }

    glm::mat4 world(EntityId_t id) override {
        const entt::entity entity = toEntt(id);
        return m_registry.valid(entity) ? worldOf(entity) : glm::mat4{1.0f};
    }

    // --- Control ---

    bool makePawn(EntityId_t id) override {
        const entt::entity entity = toEntt(id);
        if (!m_registry.valid(entity)) {
            return false;
        }
        if (!m_registry.all_of<Pawn_t>(entity)) {
            m_registry.emplace<Pawn_t>(entity);
        }
        return true;
    }

    EntityId_t createController(bool protectsPawn) override {
        const EntityId_t id = create();
        m_registry.emplace<Controller_t>(toEntt(id), Controller_t{.protectsPawn = protectsPawn});
        return id;
    }

    bool possess(EntityId_t controllerId, EntityId_t pawnId) override {
        const entt::entity controller = toEntt(controllerId);
        const entt::entity pawn = toEntt(pawnId);
        if (!isController(controller) || !isPawn(pawn)) {
            return false;
        }
        const entt::entity previous = controllerOfPawn(pawn);
        if (previous == controller) {
            return true;
        }
        if (previous != entt::null && m_registry.get<Controller_t>(previous).protectsPawn) {
            return false;
        }

        release(controller);  // drop the old pawn (it returns to its own displaced controller)
        m_registry.get<Controller_t>(controller).viewTarget = entt::null;

        // The old controller (a bot) loses the pawn but is remembered so it can get it back.
        if (previous != entt::null) {
            m_registry.get<Controller_t>(previous).pawn = entt::null;
            push(EWorldEvent::kReleased, pawn, previous);
        }
        m_registry.get<Pawn_t>(pawn) = Pawn_t{.controller = controller, .displaced = previous};
        m_registry.get<Controller_t>(controller).pawn = pawn;
        push(EWorldEvent::kPossessed, pawn, controller);
        return true;
    }

    void unpossess(EntityId_t controllerId) override { release(toEntt(controllerId)); }

    EntityId_t pawnOf(EntityId_t controllerId) const override { return toId(pawnOfController(toEntt(controllerId))); }

    EntityId_t controllerOf(EntityId_t pawnId) const override { return toId(controllerOfPawn(toEntt(pawnId))); }

    bool setViewTarget(EntityId_t controllerId, EntityId_t targetId) override {
        const entt::entity controller = toEntt(controllerId);
        const entt::entity target = toEntt(targetId);
        if (!isController(controller) || !isPawn(target)) {
            return false;
        }
        m_registry.get<Controller_t>(controller).viewTarget = target;
        return true;
    }

    void clearViewTarget(EntityId_t controllerId) override {
        const entt::entity controller = toEntt(controllerId);
        if (isController(controller)) {
            m_registry.get<Controller_t>(controller).viewTarget = entt::null;
        }
    }

    EntityId_t viewTarget(EntityId_t controllerId) const override {
        const entt::entity controller = toEntt(controllerId);
        if (!isController(controller)) {
            return kInvalidEntity;
        }
        const entt::entity watched = m_registry.get<Controller_t>(controller).viewTarget;
        return toId(isPawn(watched) ? watched : pawnOfController(controller));
    }

    // --- Queries ---

    std::vector<EntityId_t> byTag(uint64_t mask) const override {
        std::vector<EntityId_t> result;
        for (const entt::entity entity : m_registry.view<Node_t>()) {
            if ((m_registry.get<Node_t>(entity).tags & mask) != 0) {
                result.push_back(toId(entity));
            }
        }
        return result;
    }

    std::vector<EntityId_t> byName(std::string_view name) const override {
        std::vector<EntityId_t> result;
        for (const entt::entity entity : m_registry.view<Node_t>()) {
            if (m_registry.get<Node_t>(entity).name == name) {
                result.push_back(toId(entity));
            }
        }
        return result;
    }

    std::vector<EntityId_t> all() const override {
        std::vector<EntityId_t> result;
        for (const entt::entity entity : m_registry.view<Node_t>()) {
            result.push_back(toId(entity));
        }
        return result;
    }

    // --- Events ---

    std::optional<WorldEvent_t> nextEvent() override {
        if (m_events.empty()) {
            return std::nullopt;
        }
        const WorldEvent_t event = m_events.front();
        m_events.pop_front();
        return event;
    }

private:
    [[nodiscard]] Node_t* node(EntityId_t id) {
        const entt::entity entity = toEntt(id);
        return m_registry.valid(entity) ? &m_registry.get<Node_t>(entity) : nullptr;
    }

    [[nodiscard]] const Node_t* node(EntityId_t id) const {
        const entt::entity entity = toEntt(id);
        return m_registry.valid(entity) ? &m_registry.get<Node_t>(entity) : nullptr;
    }

    void push(EWorldEvent type, entt::entity entity, entt::entity other) {
        m_events.push_back(WorldEvent_t{.type = type, .entity = toId(entity), .other = toId(other)});
    }

    // Children first, then the entity's own links, then the entity. Node references are not kept across a
    // destroy: removing a component moves others in its storage.
    void destroyEntity(entt::entity entity, EDestroyChildren mode) {
        const std::vector<entt::entity> children = m_registry.get<Node_t>(entity).children;
        for (const entt::entity child : children) {
            if (mode == EDestroyChildren::kDestroy) {
                destroyEntity(child, mode);
            } else {
                reparent(child, entt::null, EReparent::kKeepWorld);
            }
        }
        clearControlLinks(entity);
        detachFromParent(entity);
        push(EWorldEvent::kDestroyed, entity, entt::null);
        m_registry.destroy(entity);
    }

    // --- Hierarchy helpers ---

    [[nodiscard]] bool isInSubtree(entt::entity entity, entt::entity root) const {
        for (entt::entity at = entity; at != entt::null; at = m_registry.get<Node_t>(at).parent) {
            if (at == root) {
                return true;
            }
        }
        return false;
    }

    void detachFromParent(entt::entity entity) {
        const entt::entity parent = m_registry.get<Node_t>(entity).parent;
        if (parent == entt::null) {
            return;
        }
        std::vector<entt::entity>& siblings = m_registry.get<Node_t>(parent).children;
        siblings.erase(std::ranges::find(siblings, entity));
        m_registry.get<Node_t>(entity).parent = entt::null;
    }

    // Both entities are valid (or parent is null) and parent is not inside entity's subtree.
    void reparent(entt::entity entity, entt::entity parent, EReparent mode) {
        if (m_registry.get<Node_t>(entity).parent == parent) {
            return;
        }
        const glm::mat4 oldWorld = worldOf(entity);
        detachFromParent(entity);
        m_registry.get<Node_t>(entity).parent = parent;
        if (parent != entt::null) {
            m_registry.get<Node_t>(parent).children.push_back(entity);
        }
        if (mode == EReparent::kKeepWorld) {
            const glm::mat4 parentWorld = parent != entt::null ? worldOf(parent) : glm::mat4{1.0f};
            m_registry.get<Node_t>(entity).local = toTransform(glm::inverse(parentWorld) * oldWorld);
        }
        markSubtreeDirty(entity);
        push(EWorldEvent::kParentChanged, entity, parent);
    }

    // The node moved: its subtree needs new world matrices. Stops at a node that is already dirty (invariant).
    void markDirty(entt::entity entity) {
        if (!m_registry.get<Node_t>(entity).dirty) {
            markSubtreeDirty(entity);
        }
    }

    void markSubtreeDirty(entt::entity entity) {
        Node_t& n = m_registry.get<Node_t>(entity);
        n.dirty = true;
        for (const entt::entity child : n.children) {
            markDirty(child);
        }
    }

    [[nodiscard]] glm::mat4 worldOf(entt::entity entity) {
        Node_t& n = m_registry.get<Node_t>(entity);
        if (n.dirty) {
            const glm::mat4 parentWorld = n.parent != entt::null ? worldOf(n.parent) : glm::mat4{1.0f};
            n.world = parentWorld * toMatrix(n.local);
            n.dirty = false;
        }
        return n.world;
    }

    // --- Control helpers (entt side) ---

    [[nodiscard]] bool isPawn(entt::entity entity) const {
        return entity != entt::null && m_registry.valid(entity) && m_registry.all_of<Pawn_t>(entity);
    }

    [[nodiscard]] bool isController(entt::entity entity) const {
        return entity != entt::null && m_registry.valid(entity) && m_registry.all_of<Controller_t>(entity);
    }

    [[nodiscard]] entt::entity pawnOfController(entt::entity controller) const {
        if (!isController(controller)) {
            return entt::null;
        }
        const entt::entity pawn = m_registry.get<Controller_t>(controller).pawn;
        return isPawn(pawn) ? pawn : entt::null;
    }

    [[nodiscard]] entt::entity controllerOfPawn(entt::entity pawn) const {
        if (!isPawn(pawn)) {
            return entt::null;
        }
        const entt::entity controller = m_registry.get<Pawn_t>(pawn).controller;
        return isController(controller) ? controller : entt::null;
    }

    // unpossess: the pawn goes free, or back to its displaced controller if that one has no pawn now.
    void release(entt::entity controller) {
        const entt::entity pawn = pawnOfController(controller);
        if (pawn == entt::null) {
            return;
        }
        m_registry.get<Controller_t>(controller).pawn = entt::null;
        Pawn_t& state = m_registry.get<Pawn_t>(pawn);
        const entt::entity heir = state.displaced;
        state = Pawn_t{};
        push(EWorldEvent::kReleased, pawn, controller);

        if (isController(heir) && pawnOfController(heir) == entt::null) {
            m_registry.get<Pawn_t>(pawn).controller = heir;
            m_registry.get<Controller_t>(heir).pawn = pawn;
            push(EWorldEvent::kPossessed, pawn, heir);
        }
    }

    // Before an entity dies: a dying controller releases its pawn; a dying pawn is taken from its controller.
    void clearControlLinks(entt::entity entity) {
        if (isController(entity)) {
            release(entity);
        }
        if (isPawn(entity)) {
            const entt::entity controller = controllerOfPawn(entity);
            if (controller != entt::null) {
                m_registry.get<Controller_t>(controller).pawn = entt::null;
                push(EWorldEvent::kReleased, entity, controller);
            }
        }
    }

    entt::registry m_registry;
    std::deque<WorldEvent_t> m_events;
};

// Interface: IWorldFactory (WorldFactory001). Owns every world it created until destroyWorld or module exit.
class CWorldFactory final : public IWorldFactory {
public:
    IWorld* createWorld() override {
        m_worlds.push_back(std::make_unique<CWorld>());
        ZIGZAG_LOG_DEBUG("world", "world created ({} alive)", m_worlds.size());
        return m_worlds.back().get();
    }

    void destroyWorld(IWorld* world) override {
        std::erase_if(m_worlds, [world](const std::unique_ptr<CWorld>& owned) { return owned.get() == world; });
    }

private:
    std::vector<std::unique_ptr<CWorld>> m_worlds;
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CWorldFactory, IWorldFactory, kWorldFactoryInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
