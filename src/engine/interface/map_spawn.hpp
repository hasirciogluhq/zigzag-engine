#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "engine/interface/i_map.hpp"
#include "engine/interface/i_world.hpp"

// Turns a map document into game objects. Header-only, for the game and its host: the game registers a function per
// class name; what the function builds (ECS components, bodies, nothing) is its own business.
namespace zigzag::maps {

// What a class function is called with.
struct Spawn_t {
    const IMapDocument& map;
    const MapEntity_t& entity;
    // The IWorld entity made for it; kInvalidEntity when no world was given.
    EntityId_t worldEntity = kInvalidEntity;
};

using SpawnFn = std::function<void(const Spawn_t&)>;

struct SpawnResult_t {
    uint32_t spawned = 0;                                   // a function was called
    uint32_t unhandled = 0;                                 // no function for the class, no fallback
    std::unordered_map<MapId_t, EntityId_t> worldEntities;  // empty without a world
};

// The IWorld entity of one map entity: its transform, parent (already made, or kInvalidEntity) and name;
// userData = the map id.
inline EntityId_t createWorldEntity(IWorld& world, const IMapDocument& map, const MapEntity_t& entity, EntityId_t parent) {
    const EntityId_t made = world.create();
    if (parent != kInvalidEntity) {
        world.setParent(made, parent, EReparent::kKeepLocal);
    }
    world.setLocal(made, entity.transform);
    world.setName(made, map.text(entity.name));
    world.setUserData(made, entity.id);
    return made;
}

class CSpawner {
public:
    // The function of a class; a second one replaces the first.
    void add(std::string_view className, SpawnFn fn) { m_functions.insert_or_assign(std::string{className}, std::move(fn)); }
    // Called for every class without a function of its own.
    void setFallback(SpawnFn fn) { m_fallback = std::move(fn); }

    // Calls the class function of every entity, parents first. With a world, each entity (handled or not, so no parent
    // is missing) gets an IWorld entity before its function is called. Refused, with nothing spawned: a missing or
    // cyclic parent. The document must not change while this runs.
    std::expected<SpawnResult_t, std::string> spawn(const IMapDocument& map, IWorld* world = nullptr) const {
        const std::span<const MapEntity_t> entities = map.entities();
        const std::vector<uint32_t> order = map.parentsFirst();
        if (order.size() != entities.size()) {
            return std::unexpected(std::string{"the map has a parent cycle"});
        }
        for (const MapEntity_t& entity : entities) {
            if (entity.parent != kNoMapEntity && map.find(entity.parent) == nullptr) {
                return std::unexpected("entity " + std::to_string(entity.id) + ": parent " + std::to_string(entity.parent) + " does not exist");
            }
        }

        // Resolved once: below, a class is a number.
        std::unordered_map<MapName_t, const SpawnFn*> functions;
        for (const auto& [className, fn] : m_functions) {
            if (const MapName_t name = map.findName(className); name != kUnknownMapName) {
                functions.emplace(name, &fn);
            }
        }

        SpawnResult_t result;
        for (const uint32_t index : order) {
            const MapEntity_t& entity = entities[index];
            EntityId_t worldEntity = kInvalidEntity;
            if (world != nullptr) {
                const EntityId_t parent = entity.parent != kNoMapEntity ? result.worldEntities.at(entity.parent) : kInvalidEntity;
                worldEntity = createWorldEntity(*world, map, entity, parent);
                result.worldEntities.emplace(entity.id, worldEntity);
            }
            const auto own = functions.find(entity.className);
            const SpawnFn& fn = own != functions.end() ? *own->second : m_fallback;
            if (!fn) {
                ++result.unhandled;
                continue;
            }
            fn(Spawn_t{.map = map, .entity = entity, .worldEntity = worldEntity});
            ++result.spawned;
        }
        return result;
    }

private:
    std::unordered_map<std::string, SpawnFn> m_functions;
    SpawnFn m_fallback;
};

}  // namespace zigzag::maps
