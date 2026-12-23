#include "engine/map/map_document.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>

namespace zigzag {
namespace {

constexpr std::size_t kArenaBlock = 64 * 1024;
constexpr std::size_t kArenaAlign = alignof(int64_t);
constexpr std::size_t kTolerableUnusedProperties = 1024;

// The bytes of a text or an array; empty for the values that hold their data themselves.
std::span<const std::byte> payloadOf(const MapValue_t& value) {
    if (const auto* text = std::get_if<std::string_view>(&value)) {
        return std::as_bytes(std::span{*text});
    }
    if (const auto* ints = std::get_if<std::span<const int64_t>>(&value)) {
        return std::as_bytes(*ints);
    }
    if (const auto* floats = std::get_if<std::span<const float>>(&value)) {
        return std::as_bytes(*floats);
    }
    return {};
}

// value with its text or array at `at` (which holds a copy of the payload).
MapValue_t pointedAt(const MapValue_t& value, const std::byte* at) {
    if (const auto* text = std::get_if<std::string_view>(&value)) {
        return std::string_view{reinterpret_cast<const char*>(at), text->size()};
    }
    if (const auto* ints = std::get_if<std::span<const int64_t>>(&value)) {
        return std::span<const int64_t>{reinterpret_cast<const int64_t*>(at), ints->size()};
    }
    if (const auto* floats = std::get_if<std::span<const float>>(&value)) {
        return std::span<const float>{reinterpret_cast<const float*>(at), floats->size()};
    }
    return value;
}

template <typename Vec>
bool allFinite(const Vec& vec) {
    for (glm::length_t i = 0; i < vec.length(); ++i) {
        if (!std::isfinite(vec[i])) {
            return false;
        }
    }
    return true;
}

struct Finite_t {
    bool operator()(float value) const { return std::isfinite(value); }
    bool operator()(const glm::vec2& value) const { return allFinite(value); }
    bool operator()(const glm::vec3& value) const { return allFinite(value); }
    bool operator()(const glm::vec4& value) const { return allFinite(value); }
    bool operator()(const MapColor_t& value) const { return allFinite(value.rgba); }
    bool operator()(std::span<const float> value) const {
        return std::ranges::all_of(value, [](float item) { return std::isfinite(item); });
    }
    bool operator()(const auto&) const { return true; }
};

bool isFinite(const Transform_t& t) {
    return allFinite(t.translation) && allFinite(t.rotation) && allFinite(t.scale);
}

}  // namespace

std::byte* CValueArena::take(std::size_t bytes) {
    if (bytes == 0) {
        return nullptr;
    }
    const std::size_t start = (m_used + kArenaAlign - 1) / kArenaAlign * kArenaAlign;
    if (m_blocks.empty() || start > m_blocks.back().size() || bytes > m_blocks.back().size() - start) {
        m_blocks.emplace_back(std::max(bytes, kArenaBlock));
        m_used = bytes;
        return m_blocks.back().data();
    }
    m_used = start + bytes;
    return m_blocks.back().data() + start;
}

CMapDocument::CMapDocument() {
    intern("");  // kEmptyMapName
}

// --- names ---

MapName_t CMapDocument::intern(std::string_view text) {
    if (const auto known = m_nameIndex.find(text); known != m_nameIndex.end()) {
        return known->second;
    }
    const auto name = static_cast<MapName_t>(m_names.size());
    m_names.emplace_back(text);
    m_nameIndex.emplace(m_names.back(), name);
    return name;
}

MapName_t CMapDocument::findName(std::string_view text) const {
    const auto known = m_nameIndex.find(text);
    return known != m_nameIndex.end() ? known->second : kUnknownMapName;
}

std::string_view CMapDocument::text(MapName_t name) const {
    return name < m_names.size() ? std::string_view{m_names[name]} : std::string_view{};
}

// --- entities ---

const MapEntity_t* CMapDocument::find(MapId_t id) const {
    const auto at = m_idIndex.find(id);
    return at != m_idIndex.end() ? &m_entities[at->second] : nullptr;
}

MapEntity_t* CMapDocument::edit(MapId_t id) {
    const auto at = m_idIndex.find(id);
    return at != m_idIndex.end() ? &m_entities[at->second] : nullptr;
}

std::span<const uint32_t> CMapDocument::ofClass(MapName_t className) const {
    const auto at = m_classIndex.find(className);
    return at != m_classIndex.end() ? std::span<const uint32_t>{at->second} : std::span<const uint32_t>{};
}

CMapDocument::Order_t CMapDocument::order() const {
    enum class EState : uint8_t { kNew, kOnPath, kPlaced, kLeftOut };
    std::vector<EState> states(m_entities.size(), EState::kNew);
    Order_t result;
    result.placed.reserve(m_entities.size());
    std::vector<uint32_t> path;  // from an entity up to its first ancestor that is already decided
    for (uint32_t start = 0; start < m_entities.size(); ++start) {
        path.clear();
        EState above = EState::kPlaced;  // what the path ends at: nothing counts as placed
        uint32_t at = start;
        while (true) {
            if (states[at] != EState::kNew) {
                above = states[at];
                break;
            }
            states[at] = EState::kOnPath;
            path.push_back(at);
            const auto parent = m_idIndex.find(m_entities[at].parent);
            if (parent == m_idIndex.end()) {
                break;
            }
            at = parent->second;
        }
        if (above == EState::kOnPath) {
            result.cycles.push_back(at);
        }
        const bool placed = above == EState::kPlaced;
        for (auto item = path.rbegin(); item != path.rend(); ++item) {
            states[*item] = placed ? EState::kPlaced : EState::kLeftOut;
            if (placed) {
                result.placed.push_back(*item);
            }
        }
    }
    return result;
}

std::vector<uint32_t> CMapDocument::parentsFirst() const {
    return order().placed;
}

MapId_t CMapDocument::add(const MapEntityDesc_t& desc) {
    const MapId_t id = desc.id != kNoMapEntity ? desc.id : m_nextId;
    const auto index = static_cast<uint32_t>(m_entities.size());
    if (id == kNoMapEntity || !m_idIndex.emplace(id, index).second) {
        return kNoMapEntity;
    }
    if (m_nextId != 0 && id >= m_nextId) {
        m_nextId = id + 1;  // wraps to 0 after the last id: none left
    }
    const MapName_t className = intern(desc.className);
    m_entities.push_back({.id = id, .parent = desc.parent, .className = className, .name = intern(desc.name), .flags = desc.flags,
                          .transform = desc.transform});
    m_classIndex[className].push_back(index);
    return id;
}

void CMapDocument::raiseNextId(MapId_t id) {
    // 0 is "none left", the highest state there is.
    if (m_nextId != 0 && (id == 0 || id > m_nextId)) {
        m_nextId = id;
    }
}

uint32_t CMapDocument::remove(std::span<const MapId_t> ids) {
    std::vector<bool> gone(m_entities.size(), false);
    for (const MapId_t id : ids) {
        if (const auto at = m_idIndex.find(id); at != m_idIndex.end()) {
            gone[at->second] = true;
        }
    }
    for (const uint32_t index : parentsFirst()) {
        const auto parent = m_idIndex.find(m_entities[index].parent);
        if (parent != m_idIndex.end() && gone[parent->second]) {
            gone[index] = true;
        }
    }
    const auto count = static_cast<uint32_t>(std::ranges::count(gone, true));
    if (count == 0) {
        return 0;
    }

    std::vector<MapEntity_t> kept;
    kept.reserve(m_entities.size() - count);
    m_idIndex.clear();
    m_classIndex.clear();
    for (std::size_t i = 0; i < m_entities.size(); ++i) {
        if (gone[i]) {
            continue;
        }
        const auto index = static_cast<uint32_t>(kept.size());
        m_idIndex.emplace(m_entities[i].id, index);
        m_classIndex[m_entities[i].className].push_back(index);
        kept.push_back(m_entities[i]);
    }
    m_entities = std::move(kept);
    compact();
    return count;
}

bool CMapDocument::setClass(MapId_t id, std::string_view className) {
    MapEntity_t* entity = edit(id);
    if (entity == nullptr) {
        return false;
    }
    const auto index = static_cast<uint32_t>(entity - m_entities.data());
    std::vector<uint32_t>& before = m_classIndex[entity->className];
    before.erase(std::ranges::lower_bound(before, index));
    entity->className = intern(className);
    std::vector<uint32_t>& after = m_classIndex[entity->className];
    after.insert(std::ranges::lower_bound(after, index), index);
    return true;
}

bool CMapDocument::setName(MapId_t id, std::string_view name) {
    MapEntity_t* entity = edit(id);
    if (entity != nullptr) {
        entity->name = intern(name);
    }
    return entity != nullptr;
}

bool CMapDocument::setParent(MapId_t id, MapId_t parent) {
    MapEntity_t* entity = edit(id);
    if (entity != nullptr) {
        entity->parent = parent;
    }
    return entity != nullptr;
}

bool CMapDocument::setTransform(MapId_t id, const Transform_t& transform) {
    MapEntity_t* entity = edit(id);
    if (entity != nullptr) {
        entity->transform = transform;
    }
    return entity != nullptr;
}

bool CMapDocument::setFlags(MapId_t id, uint32_t flags) {
    MapEntity_t* entity = edit(id);
    if (entity != nullptr) {
        entity->flags = flags;
    }
    return entity != nullptr;
}

// --- properties ---

std::span<const MapProperty_t> CMapDocument::properties(MapId_t owner) const {
    if (owner == kMapItself) {
        return std::span{m_properties}.subspan(m_mapFirst, m_mapCount);
    }
    const MapEntity_t* entity = find(owner);
    return entity != nullptr ? properties(*entity) : std::span<const MapProperty_t>{};
}

std::span<const MapProperty_t> CMapDocument::properties(const MapEntity_t& entity) const {
    return std::span{m_properties}.subspan(entity.firstProperty, entity.propertyCount);
}

const MapValue_t* CMapDocument::property(MapId_t owner, MapName_t key) const {
    const std::span<const MapProperty_t> all = properties(owner);
    const auto found = std::ranges::find(all, key, &MapProperty_t::key);
    return found != all.end() ? &found->value : nullptr;
}

CMapDocument::Range_t CMapDocument::rangeOf(MapId_t owner) {
    if (owner == kMapItself) {
        return {.first = &m_mapFirst, .count = &m_mapCount};
    }
    MapEntity_t* entity = edit(owner);
    return entity != nullptr ? Range_t{.first = &entity->firstProperty, .count = &entity->propertyCount} : Range_t{};
}

MapProperty_t* CMapDocument::findProperty(const Range_t& range, MapName_t key) {
    const std::span<MapProperty_t> all = std::span{m_properties}.subspan(*range.first, *range.count);
    const auto found = std::ranges::find(all, key, &MapProperty_t::key);
    return found != all.end() ? &*found : nullptr;
}

MapValue_t CMapDocument::keep(const MapValue_t& value, const MapValue_t* old) {
    const std::span<const std::byte> bytes = payloadOf(value);
    const std::span<const std::byte> room = old != nullptr ? payloadOf(*old) : std::span<const std::byte>{};
    std::byte* at = nullptr;
    if (bytes.size() <= room.size()) {
        at = const_cast<std::byte*>(room.data());  // this document's own arena
        m_unusedBytes += room.size() - bytes.size();
    } else {
        at = m_arena.take(bytes.size());
        m_arenaBytes += bytes.size();
        m_unusedBytes += room.size();
    }
    if (!bytes.empty()) {
        std::memmove(at, bytes.data(), bytes.size());  // the new value may be a part of the old one
    }
    return pointedAt(value, at);
}

bool CMapDocument::setProperty(MapId_t owner, std::string_view key, const MapValue_t& value) {
    const Range_t range = rangeOf(owner);
    if (range.first == nullptr) {
        return false;
    }
    const MapName_t name = intern(key);
    MapProperty_t* property = findProperty(range, name);
    if (property == nullptr) {
        return appendProperty(owner, name, value);
    }
    property->value = keep(value, &property->value);
    compactIfWasteful();
    return true;
}

bool CMapDocument::appendProperty(MapId_t owner, MapName_t key, const MapValue_t& value) {
    const Range_t range = rangeOf(owner);
    if (range.first == nullptr) {
        return false;
    }
    const MapProperty_t added{.key = key, .value = keep(value, nullptr)};  // first: value may point into m_properties
    const std::size_t first = *range.first;
    const std::size_t count = *range.count;
    if (count == 0) {
        *range.first = static_cast<uint32_t>(m_properties.size());
    } else if (first + count != m_properties.size()) {
        // Something lies behind them: move them to the end, where they can grow.
        const std::size_t end = m_properties.size();
        m_properties.resize(end + count);
        std::copy_n(m_properties.begin() + static_cast<std::ptrdiff_t>(first), count, m_properties.begin() + static_cast<std::ptrdiff_t>(end));
        *range.first = static_cast<uint32_t>(end);
        m_unusedProperties += count;
    }
    m_properties.push_back(added);
    ++*range.count;
    compactIfWasteful();
    return true;
}

bool CMapDocument::removeProperty(MapId_t owner, std::string_view key) {
    const Range_t range = rangeOf(owner);
    MapProperty_t* property = range.first != nullptr ? findProperty(range, findName(key)) : nullptr;
    if (property == nullptr) {
        return false;
    }
    m_unusedBytes += payloadOf(property->value).size();
    MapProperty_t* end = m_properties.data() + *range.first + *range.count;
    std::copy(property + 1, end, property);
    --*range.count;
    ++m_unusedProperties;
    compactIfWasteful();
    return true;
}

void CMapDocument::compactIfWasteful() {
    if (m_unusedProperties > m_properties.size() / 2 + kTolerableUnusedProperties || m_unusedBytes > m_arenaBytes / 2 + kArenaBlock) {
        compact();
    }
}

void CMapDocument::compact() {
    const std::vector<MapProperty_t> oldProperties = std::move(m_properties);
    const CValueArena oldArena = std::move(m_arena);  // alive until every value is copied
    m_properties = {};
    m_arena = {};
    m_arenaBytes = 0;
    m_unusedBytes = 0;
    m_unusedProperties = 0;
    const auto move = [&](uint32_t& first, uint32_t count) {
        const auto start = static_cast<uint32_t>(m_properties.size());
        for (const MapProperty_t& property : std::span{oldProperties}.subspan(first, count)) {
            m_properties.push_back({.key = property.key, .value = keep(property.value, nullptr)});
        }
        first = start;
    };
    move(m_mapFirst, m_mapCount);
    for (MapEntity_t& entity : m_entities) {
        move(entity.firstProperty, entity.propertyCount);
    }
}

// --- chunks ---

const MapChunk_t* CMapDocument::chunk(std::string_view name) const {
    const auto found = std::ranges::find(m_chunks, name, &MapChunk_t::name);
    return found != m_chunks.end() ? &*found : nullptr;
}

void CMapDocument::setChunk(std::string_view name, uint32_t version, std::vector<uint8_t> bytes) {
    MapChunk_t item{.name = std::string{name}, .version = version, .bytes = std::move(bytes)};
    const auto found = std::ranges::find(m_chunks, name, &MapChunk_t::name);
    if (found != m_chunks.end()) {
        *found = std::move(item);
    } else {
        m_chunks.push_back(std::move(item));
    }
}

bool CMapDocument::removeChunk(std::string_view name) {
    const auto found = std::ranges::find(m_chunks, name, &MapChunk_t::name);
    if (found == m_chunks.end()) {
        return false;
    }
    m_chunks.erase(found);
    return true;
}

// --- validation ---

std::string CMapDocument::describe(const MapEntity_t& entity) const {
    const std::string_view name = text(entity.name);
    return name.empty() ? std::format("entity {} ({})", entity.id, text(entity.className))
                        : std::format("entity {} ({} '{}')", entity.id, text(entity.className), name);
}

void CMapDocument::validateProperties(MapId_t owner, const std::string& who, std::vector<MapProblem_t>& problems) const {
    for (const MapProperty_t& property : properties(owner)) {
        const auto* reference = std::get_if<MapRef_t>(&property.value);
        if (reference != nullptr && reference->entity != kNoMapEntity && find(reference->entity) == nullptr) {
            problems.push_back({.type = EMapProblem::kDanglingReference, .entity = owner, .other = reference->entity,
                                .text = std::format("{}: property '{}' names entity {}, which does not exist", who, text(property.key),
                                                    reference->entity)});
        }
        if (!std::visit(Finite_t{}, property.value)) {
            problems.push_back({.type = EMapProblem::kNotFinite, .entity = owner,
                                .text = std::format("{}: property '{}' is not a finite number", who, text(property.key))});
        }
    }
}

std::vector<MapProblem_t> CMapDocument::validate() const {
    std::vector<MapProblem_t> problems;
    validateProperties(kMapItself, "the map", problems);
    for (const MapEntity_t& entity : m_entities) {
        const std::string who = describe(entity);
        if (entity.parent != kNoMapEntity && find(entity.parent) == nullptr) {
            problems.push_back({.type = EMapProblem::kMissingParent, .entity = entity.id, .other = entity.parent,
                                .text = std::format("{}: parent {} does not exist", who, entity.parent)});
        }
        if (!isFinite(entity.transform)) {
            problems.push_back({.type = EMapProblem::kNotFinite, .entity = entity.id,
                                .text = std::format("{}: the transform is not finite", who)});
        }
        validateProperties(entity.id, who, problems);
    }
    for (const uint32_t index : order().cycles) {
        const MapEntity_t& entity = m_entities[index];
        problems.push_back({.type = EMapProblem::kParentCycle, .entity = entity.id, .other = entity.parent,
                            .text = std::format("{}: is its own ancestor (parent cycle)", describe(entity))});
    }
    return problems;
}

}  // namespace zigzag
