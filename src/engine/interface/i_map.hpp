#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_world.hpp"

namespace zigzag {

// map.dll interface: maps as data, for any game. See docs/map.md.
//
// A document holds map-level properties, entities (a class name, a transform, properties) and named binary chunks. The
// engine gives none of it a meaning: classes, keys and chunk bytes are the game's, and what it does not know it keeps.
// Two formats of the same document: JSON for editing, binary for shipping. Turning a document into game objects is
// maps::CSpawner (map_spawn.hpp).

// An entity's id: unique in its map and kept across save and load, so a server and its clients that load the same map
// name the same entity. 0 is never an entity: as a parent it means none, as a property owner the map itself.
using MapId_t = uint32_t;
inline constexpr MapId_t kNoMapEntity = 0;
inline constexpr MapId_t kMapItself = 0;

// An interned text (class name, entity name, property key) of one document: equal texts have equal numbers.
using MapName_t = uint32_t;
inline constexpr MapName_t kEmptyMapName = 0;             // ""
inline constexpr MapName_t kUnknownMapName = 0xFFFFFFFF;  // a text the document does not hold; matches nothing

// Entity flags. Bits 0-15 are the engine's, 16-31 the game's; unknown bits are kept.
inline constexpr uint32_t kMapReplicated = 1u << 0;   // its state is sent over the network
inline constexpr uint32_t kMapInteractive = 1u << 1;  // players can act on it
inline constexpr uint32_t kMapFirstGameFlag = 1u << 16;

// --- property values ---

struct MapColor_t {
    glm::vec4 rgba{1.0f};
    bool operator==(const MapColor_t&) const = default;
};
// A reference to another entity of the same map (kNoMapEntity: none).
struct MapRef_t {
    MapId_t entity = kNoMapEntity;
    bool operator==(const MapRef_t&) const = default;
};

// The alternatives of MapValue_t, in its order.
enum class EMapValue : uint8_t { kBool, kInt, kFloat, kVec2, kVec3, kVec4, kColor, kString, kEntity, kInts, kFloats };

// A view: texts and arrays point into the document (when read) or at the caller's data (when set, which copies).
using MapValue_t = std::variant<bool, int64_t, float, glm::vec2, glm::vec3, glm::vec4, MapColor_t, std::string_view, MapRef_t,
                                std::span<const int64_t>, std::span<const float>>;

[[nodiscard]] inline EMapValue typeOf(const MapValue_t& value) {
    return static_cast<EMapValue>(value.index());
}

struct MapProperty_t {
    MapName_t key = kEmptyMapName;
    MapValue_t value;
};

// --- entities and chunks ---

struct MapEntity_t {
    MapId_t id = kNoMapEntity;
    MapId_t parent = kNoMapEntity;
    MapName_t className = kEmptyMapName;
    MapName_t name = kEmptyMapName;
    uint32_t flags = 0;
    // Where its properties are stored: read them with IMapDocument::properties().
    uint32_t firstProperty = 0;
    uint32_t propertyCount = 0;
    Transform_t transform;  // relative to the parent
};

struct MapEntityDesc_t {
    MapId_t id = kNoMapEntity;  // kNoMapEntity: the next free one
    std::string_view className;
    std::string_view name;
    MapId_t parent = kNoMapEntity;
    Transform_t transform;
    uint32_t flags = 0;
};

// Bytes the engine never looks into ("terrain", "navmesh"). The version is the owner's own number.
struct MapChunk_t {
    std::string name;
    uint32_t version = 0;
    std::vector<uint8_t> bytes;
};

// --- validation ---

enum class EMapProblem : uint8_t {
    kMissingParent,      // other = the parent that does not exist
    kParentCycle,        // the entity is its own ancestor (one problem per cycle)
    kDanglingReference,  // a kEntity property names an entity that does not exist (other)
    kNotFinite,          // a NaN or an infinity in a transform or a property
};

struct MapProblem_t {
    EMapProblem type = EMapProblem::kMissingParent;
    MapId_t entity = kMapItself;
    MapId_t other = kNoMapEntity;
    std::string text;  // for people: names the entity, its class and the property
};

// One map. Plain data: any number of threads may read it while nobody changes it. Spans, pointers and text views it
// hands out are valid until the next change.
class IMapDocument {
public:
    virtual ~IMapDocument() = default;

    // --- names ---
    virtual MapName_t intern(std::string_view text) = 0;
    [[nodiscard]] virtual MapName_t findName(std::string_view text) const = 0;  // kUnknownMapName: not in the document
    [[nodiscard]] virtual std::string_view text(MapName_t name) const = 0;

    // --- entities ---
    // All of them, contiguous, in the order they were added (and saved).
    [[nodiscard]] virtual std::span<const MapEntity_t> entities() const = 0;
    [[nodiscard]] virtual const MapEntity_t* find(MapId_t id) const = 0;
    // Indices into entities(), ascending. The list is kept up to date, so this costs one lookup.
    [[nodiscard]] virtual std::span<const uint32_t> ofClass(MapName_t className) const = 0;
    [[nodiscard]] std::span<const uint32_t> ofClass(std::string_view className) const { return ofClass(findName(className)); }
    // Indices into entities(): every parent before its children, otherwise in order. Entities in or below a parent
    // cycle are left out; one whose parent is missing counts as a root.
    [[nodiscard]] virtual std::vector<uint32_t> parentsFirst() const = 0;

    // The new entity's id. kNoMapEntity: the id is taken, or no id is left.
    virtual MapId_t add(const MapEntityDesc_t& desc) = 0;
    // Removes the entities and everything below them; returns how many went. Cheaper in one call than one by one.
    virtual uint32_t remove(std::span<const MapId_t> ids) = 0;
    // false: no such entity. A parent is not checked here (see validate()).
    virtual bool setClass(MapId_t id, std::string_view className) = 0;
    virtual bool setName(MapId_t id, std::string_view name) = 0;
    virtual bool setParent(MapId_t id, MapId_t parent) = 0;
    virtual bool setTransform(MapId_t id, const Transform_t& transform) = 0;
    virtual bool setFlags(MapId_t id, uint32_t flags) = 0;

    // --- properties (owner: an entity, or kMapItself) ---
    [[nodiscard]] virtual std::span<const MapProperty_t> properties(MapId_t owner) const = 0;
    [[nodiscard]] virtual std::span<const MapProperty_t> properties(const MapEntity_t& entity) const = 0;
    // nullptr: not set.
    [[nodiscard]] virtual const MapValue_t* property(MapId_t owner, MapName_t key) const = 0;
    [[nodiscard]] const MapValue_t* property(MapId_t owner, std::string_view key) const { return property(owner, findName(key)); }
    // Adds or replaces (the type may change). The value is copied. false: no such owner.
    virtual bool setProperty(MapId_t owner, std::string_view key, const MapValue_t& value) = 0;
    virtual bool removeProperty(MapId_t owner, std::string_view key) = 0;

    // --- chunks ---
    [[nodiscard]] virtual std::span<const MapChunk_t> chunks() const = 0;
    [[nodiscard]] virtual const MapChunk_t* chunk(std::string_view name) const = 0;  // nullptr: not there
    virtual void setChunk(std::string_view name, uint32_t version, std::vector<uint8_t> bytes) = 0;  // adds or replaces
    virtual bool removeChunk(std::string_view name) = 0;

    // Everything wrong with the document; empty when it is sound.
    [[nodiscard]] virtual std::vector<MapProblem_t> validate() const = 0;
};

using MapPtr_t = std::unique_ptr<IMapDocument>;
using MapResult_t = std::expected<MapPtr_t, std::string>;
// The end of loadAsync(), on the main thread. Move the document out of result to keep it.
using MapLoadedFn = void (*)(MapResult_t& result, void* user);

enum class EMapFormat : uint8_t {
    kJson,    // readable, for editing and version control; chunks as base64
    kBinary,  // compact and checksummed, for shipping
};

struct MapSaveOptions_t {
    EMapFormat format = EMapFormat::kJson;
    // Binary only, needs setCompression(). A document that does not shrink is stored plain.
    std::optional<ECompression> codec;
    int level = kCompressionDefaultLevel;
};

struct MapLoadOptions_t {
    // true: a document validate() finds fault with still loads (an editor opening a broken map). Duplicate ids, damaged
    // files and unknown fields are always refused.
    bool allowProblems = false;
    uint64_t maxBytes = uint64_t{1} << 30;  // refuse a file, or a decompressed document, larger than this
};

// Stateless apart from the compression handed in: every call is safe from any thread or job.
class IMap {
public:
    virtual ~IMap() = default;

    // map.dll does not link compression.dll: the host hands it in (nullptr takes it away).
    virtual void setCompression(ICompression* compression) = 0;

    [[nodiscard]] virtual MapPtr_t create() const = 0;

    // --- memory ---
    // The format is recognised by its first bytes. A document is returned whole or not at all; the error says why.
    [[nodiscard]] virtual MapResult_t decode(std::span<const uint8_t> bytes, const MapLoadOptions_t& options = {}) const = 0;
    // Does not validate: work in progress can be saved. JSON cannot hold NaN, infinities or text that is not UTF-8.
    [[nodiscard]] virtual std::expected<std::vector<uint8_t>, std::string> encode(const IMapDocument& map,
                                                                                  const MapSaveOptions_t& options = {}) const = 0;

    // --- files (through files.dll: read from the mounts, written under the write root) ---
    [[nodiscard]] virtual MapResult_t load(std::string_view path, const MapLoadOptions_t& options = {}) const = 0;
    // Reads and decodes on a worker; done(result, user) runs on the main thread inside pumpMain().
    virtual void loadAsync(std::string_view path, const MapLoadOptions_t& options, MapLoadedFn done, void* user) const = 0;
    virtual std::expected<void, std::string> save(const IMapDocument& map, std::string_view path,
                                                  const MapSaveOptions_t& options = {}) const = 0;
};

inline constexpr char kMapInterface[] = "Map001";

namespace maps {

// The value as T, or fallback when it is not set or has another type. A whole number is accepted for a float.
//   const float speed = maps::valueOr(map.property(id, "speed"), 5.0f);
template <typename T>
[[nodiscard]] T valueOr(const MapValue_t* value, T fallback) {
    if (value == nullptr) {
        return fallback;
    }
    if (const T* exact = std::get_if<T>(value)) {
        return *exact;
    }
    if constexpr (std::is_same_v<T, float>) {
        if (const int64_t* whole = std::get_if<int64_t>(value)) {
            return static_cast<float>(*whole);
        }
    }
    return fallback;
}

}  // namespace maps
}  // namespace zigzag
