#pragma once

#include "engine/interface/i_map.hpp"

#include <cstddef>
#include <deque>
#include <unordered_map>

namespace zigzag {

// Memory for the texts and arrays of property values. Blocks never move, so values can point into them.
class CValueArena {
public:
    // Aligned for every value type. nullptr for 0 bytes.
    [[nodiscard]] std::byte* take(std::size_t bytes);

private:
    std::vector<std::vector<std::byte>> m_blocks;
    std::size_t m_used = 0;  // in the last block
};

// IMapDocument on flat arrays: one of entities, one of properties (each owner's properties lie side by side), one arena
// for texts and arrays. Changes leave unused slots and bytes behind; compact() drops them once they outweigh the rest.
class CMapDocument final : public IMapDocument {
public:
    CMapDocument();

    MapName_t intern(std::string_view text) override;
    [[nodiscard]] MapName_t findName(std::string_view text) const override;
    [[nodiscard]] std::string_view text(MapName_t name) const override;

    [[nodiscard]] std::span<const MapEntity_t> entities() const override { return m_entities; }
    [[nodiscard]] const MapEntity_t* find(MapId_t id) const override;
    [[nodiscard]] std::span<const uint32_t> ofClass(MapName_t className) const override;
    [[nodiscard]] std::vector<uint32_t> parentsFirst() const override;

    MapId_t add(const MapEntityDesc_t& desc) override;
    uint32_t remove(std::span<const MapId_t> ids) override;
    bool setClass(MapId_t id, std::string_view className) override;
    bool setName(MapId_t id, std::string_view name) override;
    bool setParent(MapId_t id, MapId_t parent) override;
    bool setTransform(MapId_t id, const Transform_t& transform) override;
    bool setFlags(MapId_t id, uint32_t flags) override;

    [[nodiscard]] std::span<const MapProperty_t> properties(MapId_t owner) const override;
    [[nodiscard]] std::span<const MapProperty_t> properties(const MapEntity_t& entity) const override;
    [[nodiscard]] const MapValue_t* property(MapId_t owner, MapName_t key) const override;
    bool setProperty(MapId_t owner, std::string_view key, const MapValue_t& value) override;
    bool removeProperty(MapId_t owner, std::string_view key) override;

    [[nodiscard]] std::span<const MapChunk_t> chunks() const override { return m_chunks; }
    [[nodiscard]] const MapChunk_t* chunk(std::string_view name) const override;
    void setChunk(std::string_view name, uint32_t version, std::vector<uint8_t> bytes) override;
    bool removeChunk(std::string_view name) override;

    [[nodiscard]] std::vector<MapProblem_t> validate() const override;

    // --- for the readers and writers ---
    // The id the next entity gets. Saved, so the id of a deleted entity is not given to a new one.
    [[nodiscard]] MapId_t nextId() const { return m_nextId; }
    void raiseNextId(MapId_t id);
    // Without looking for the key first: the caller knows it is new to this owner. false: no such owner.
    bool appendProperty(MapId_t owner, MapName_t key, const MapValue_t& value);
    // Without looking for the name first.
    void appendChunk(MapChunk_t chunk) { m_chunks.push_back(std::move(chunk)); }

private:
    // Where an owner's properties are.
    struct Range_t {
        uint32_t* first = nullptr;
        uint32_t* count = nullptr;
    };
    struct Order_t {
        std::vector<uint32_t> placed;    // parents first
        std::vector<uint32_t> cycles;    // one entity of each parent cycle
    };

    [[nodiscard]] MapEntity_t* edit(MapId_t id);
    [[nodiscard]] Range_t rangeOf(MapId_t owner);  // null pointers: no such owner
    [[nodiscard]] MapProperty_t* findProperty(const Range_t& range, MapName_t key);
    [[nodiscard]] Order_t order() const;
    [[nodiscard]] std::string describe(const MapEntity_t& entity) const;
    void validateProperties(MapId_t owner, const std::string& who, std::vector<MapProblem_t>& problems) const;
    // A copy of value whose text or array lives in m_arena, over the bytes of old when they are enough.
    [[nodiscard]] MapValue_t keep(const MapValue_t& value, const MapValue_t* old);
    void compactIfWasteful();
    void compact();

    std::deque<std::string> m_names;  // a deque: the keys of m_nameIndex point into it
    std::unordered_map<std::string_view, MapName_t> m_nameIndex;

    std::vector<MapEntity_t> m_entities;
    std::unordered_map<MapId_t, uint32_t> m_idIndex;
    std::unordered_map<MapName_t, std::vector<uint32_t>> m_classIndex;
    MapId_t m_nextId = 1;  // 0: none left

    std::vector<MapProperty_t> m_properties;
    uint32_t m_mapFirst = 0;  // the map's own properties
    uint32_t m_mapCount = 0;
    std::size_t m_unusedProperties = 0;
    CValueArena m_arena;
    std::size_t m_arenaBytes = 0;  // handed out, unused ones included
    std::size_t m_unusedBytes = 0;

    std::vector<MapChunk_t> m_chunks;
};

}  // namespace zigzag
