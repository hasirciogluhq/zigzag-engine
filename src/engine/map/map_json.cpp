#include "engine/map/map_formats.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <initializer_list>
#include <limits>
#include <unordered_set>

#include <nlohmann/json.hpp>

// The readable format: docs/map.md.
namespace zigzag::map_format {
namespace {

// Floats stay floats (0.1 is written as 0.1), keys keep their order.
using json = nlohmann::basic_json<nlohmann::ordered_map, std::vector, std::string, bool, int64_t, uint64_t, float>;

constexpr char kFormatName[] = "zigzag-map";
constexpr int kVersion = 1;

struct Flag_t {
    std::string_view name;
    uint32_t bit;
};
constexpr std::array kFlags{Flag_t{"replicated", kMapReplicated}, Flag_t{"interactive", kMapInteractive}};

// --- base64 (chunks) ---

constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string toBase64(std::span<const uint8_t> bytes) {
    std::string text;
    text.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t count = std::min<std::size_t>(3, bytes.size() - i);
        uint32_t group = 0;
        for (std::size_t k = 0; k < 3; ++k) {
            group = (group << 8) | (k < count ? bytes[i + k] : 0u);
        }
        for (std::size_t k = 0; k < 4; ++k) {
            text.push_back(k <= count ? kBase64[(group >> (18 - 6 * k)) & 63] : '=');
        }
    }
    return text;
}

std::optional<std::vector<uint8_t>> fromBase64(std::string_view text) {
    static const std::array<int, 256> kDigits = [] {
        std::array<int, 256> digits{};
        digits.fill(-1);
        for (std::size_t i = 0; i < kBase64.size(); ++i) {
            digits[static_cast<uint8_t>(kBase64[i])] = static_cast<int>(i);
        }
        return digits;
    }();
    if (text.size() % 4 != 0) {
        return std::nullopt;
    }
    const std::size_t padding = text.ends_with("==") ? 2 : text.ends_with('=') ? 1 : 0;
    text.remove_suffix(padding);
    std::vector<uint8_t> bytes;
    bytes.reserve(text.size() / 4 * 3 + 2);
    uint32_t bits = 0;
    int have = 0;
    for (const char character : text) {
        const int digit = kDigits[static_cast<uint8_t>(character)];
        if (digit < 0) {
            return std::nullopt;
        }
        bits = (bits << 6) | static_cast<uint32_t>(digit);
        have += 6;
        if (have >= 8) {
            have -= 8;
            bytes.push_back(static_cast<uint8_t>(bits >> have));
        }
    }
    return bytes;
}

// --- writing ---

template <typename Vec>
json vecToJson(const Vec& vec) {
    json array = json::array();
    for (glm::length_t i = 0; i < vec.length(); ++i) {
        array.push_back(vec[i]);
    }
    return array;
}

template <typename T>
json arrayToJson(std::span<const T> values) {
    json array = json::array();
    for (const T value : values) {
        array.push_back(value);
    }
    return array;
}

// {"vec3": [1, 2, 3]}: a value whose type JSON cannot tell.
json tagged(const char* type, json value) {
    json object = json::object();
    object[type] = std::move(value);
    return object;
}

struct ValueToJson_t {
    json operator()(bool value) const { return value; }
    json operator()(int64_t value) const { return value; }
    json operator()(float value) const { return value; }
    json operator()(const glm::vec2& value) const { return tagged("vec2", vecToJson(value)); }
    json operator()(const glm::vec3& value) const { return tagged("vec3", vecToJson(value)); }
    json operator()(const glm::vec4& value) const { return tagged("vec4", vecToJson(value)); }
    json operator()(const MapColor_t& value) const { return tagged("color", vecToJson(value.rgba)); }
    json operator()(std::string_view value) const { return std::string{value}; }
    json operator()(const MapRef_t& value) const { return tagged("entity", value.entity); }
    json operator()(std::span<const int64_t> value) const { return tagged("ints", arrayToJson(value)); }
    json operator()(std::span<const float> value) const { return tagged("floats", arrayToJson(value)); }
};

json propertiesToJson(const CMapDocument& map, std::span<const MapProperty_t> properties) {
    // Built as a list: looking every key up first would be quadratic.
    json::object_t object;
    object.reserve(properties.size());
    for (const MapProperty_t& property : properties) {
        object.push_back({std::string{map.text(property.key)}, std::visit(ValueToJson_t{}, property.value)});
    }
    return object;
}

// Names for the bits the engine knows, bit numbers for the rest.
json flagsToJson(uint32_t flags) {
    json array = json::array();
    for (uint32_t bit = 0; bit < 32; ++bit) {
        if ((flags & (1u << bit)) == 0) {
            continue;
        }
        const auto known = std::ranges::find(kFlags, 1u << bit, &Flag_t::bit);
        array.push_back(known != kFlags.end() ? json(std::string{known->name}) : json(bit));
    }
    return array;
}

json entityToJson(const CMapDocument& map, const MapEntity_t& entity) {
    json object = json::object();
    object["id"] = entity.id;
    object["class"] = std::string{map.text(entity.className)};
    if (entity.name != kEmptyMapName) {
        object["name"] = std::string{map.text(entity.name)};
    }
    if (entity.parent != kNoMapEntity) {
        object["parent"] = entity.parent;
    }
    if (entity.flags != 0) {
        object["flags"] = flagsToJson(entity.flags);
    }
    const Transform_t standard;
    const Transform_t& t = entity.transform;
    if (t.translation != standard.translation) {
        object["translation"] = vecToJson(t.translation);
    }
    if (t.rotation != standard.rotation) {
        object["rotation"] = vecToJson(glm::vec4{t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w});
    }
    if (t.scale != standard.scale) {
        object["scale"] = vecToJson(t.scale);
    }
    if (entity.propertyCount != 0) {
        object["properties"] = propertiesToJson(map, map.properties(entity));
    }
    return object;
}

// Arrays of plain values, and objects with a single such member ({"vec3": [1, 2, 3]}), stay on one line.
bool fitsOneLine(const json& value) {
    if (value.is_array()) {
        return std::ranges::none_of(value, [](const json& item) { return item.is_structured(); });
    }
    return !value.is_object() || value.empty() || (value.size() == 1 && fitsOneLine(value.front()));
}

void print(const json& value, std::size_t indent, std::string& out) {
    if (!value.is_structured()) {
        out += value.dump();
        return;
    }
    const bool oneLine = fitsOneLine(value);
    const std::string gap = oneLine ? std::string{} : "\n" + std::string(indent + 2, ' ');
    out += value.is_array() ? '[' : '{';
    bool first = true;
    for (const auto& item : value.items()) {
        out += first ? "" : oneLine ? ", " : ",";
        out += gap;
        if (value.is_object()) {
            out += json(item.key()).dump() + ": ";
        }
        print(item.value(), indent + 2, out);
        first = false;
    }
    if (!oneLine) {
        out += "\n" + std::string(indent, ' ');
    }
    out += value.is_array() ? ']' : '}';
}

// --- reading ---

// Thrown and caught inside this file: the place in the document and what is wrong there.
struct ReadError_t {
    std::string text;
};

[[noreturn]] void fail(const std::string& where, std::string_view what) {
    throw ReadError_t{std::format("{}: {}", where.empty() ? "the map" : where, what)};
}

void expectObject(const json& value, const std::string& where, std::initializer_list<std::string_view> known) {
    if (!value.is_object()) {
        fail(where, "must be an object");
    }
    for (const auto& item : value.items()) {
        if (std::ranges::find(known, item.key()) == known.end()) {
            fail(where, "unknown field \"" + item.key() + "\"");
        }
    }
}

// The member, nullptr when it is absent.
const json* member(const json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() ? &*found : nullptr;
}

const json& arrayAt(const json& value, const std::string& where) {
    if (!value.is_array()) {
        fail(where, "must be an array");
    }
    return value;
}

int64_t readInt(const json& value, const std::string& where) {
    if (!value.is_number_integer() || (value.is_number_unsigned() && value.get<uint64_t>() > uint64_t{std::numeric_limits<int64_t>::max()})) {
        fail(where, "must be a whole number of 64 bits");
    }
    return value.get<int64_t>();
}

uint32_t readUint32(const json& value, const std::string& where) {
    if (!value.is_number_unsigned() || value.get<uint64_t>() > std::numeric_limits<uint32_t>::max()) {
        fail(where, "must be a whole number from 0 to 4294967295");
    }
    return value.get<uint32_t>();
}

float readFloat(const json& value, const std::string& where) {
    if (!value.is_number()) {
        fail(where, "must be a number");
    }
    return value.get<float>();
}

std::string_view readString(const json& value, const std::string& where) {
    if (!value.is_string()) {
        fail(where, "must be a string");
    }
    return value.get_ref<const std::string&>();
}

template <typename Vec>
Vec readVec(const json& value, const std::string& where) {
    if (!value.is_array() || value.size() != static_cast<std::size_t>(Vec::length())) {
        fail(where, std::format("must be an array of {} numbers", Vec::length()));
    }
    Vec vec{};
    for (glm::length_t i = 0; i < Vec::length(); ++i) {
        vec[i] = readFloat(value[static_cast<std::size_t>(i)], where);
    }
    return vec;
}

uint32_t readFlags(const json& value, const std::string& where) {
    uint32_t flags = 0;
    for (const json& item : arrayAt(value, where)) {
        if (item.is_number_unsigned() && item.get<uint64_t>() < 32) {
            flags |= 1u << item.get<uint32_t>();
            continue;
        }
        const auto known = item.is_string() ? std::ranges::find(kFlags, item.get_ref<const std::string&>(), &Flag_t::name) : kFlags.end();
        if (known == kFlags.end()) {
            fail(where, "a flag is \"replicated\", \"interactive\" or a bit number from 0 to 31");
        }
        flags |= known->bit;
    }
    return flags;
}

class CJsonReader {
public:
    explicit CJsonReader(CMapDocument& map) : m_map(map) {}

    void read(const json& file) {
        expectObject(file, "", {"format", "version", "nextId", "properties", "entities", "chunks"});
        const json* format = member(file, "format");
        const json* version = member(file, "version");
        if (format == nullptr || *format != kFormatName) {
            fail("", "\"format\" must be \"zigzag-map\"");
        }
        if (version == nullptr || !version->is_number_integer() || *version != kVersion) {
            fail("", std::format("\"version\" must be {}", kVersion));
        }
        if (const json* properties = member(file, "properties")) {
            readProperties(kMapItself, *properties, "properties");
        }
        if (const json* entities = member(file, "entities")) {
            std::size_t index = 0;
            for (const json& entity : arrayAt(*entities, "entities")) {
                readEntity(entity, std::format("entities[{}]", index++));
            }
        }
        if (const json* nextId = member(file, "nextId")) {
            m_map.raiseNextId(readUint32(*nextId, "nextId"));
        }
        if (const json* chunks = member(file, "chunks")) {
            std::size_t index = 0;
            for (const json& chunk : arrayAt(*chunks, "chunks")) {
                readChunk(chunk, std::format("chunks[{}]", index++));
            }
        }
    }

private:
    void readEntity(const json& value, const std::string& where) {
        expectObject(value, where, {"id", "class", "name", "parent", "flags", "translation", "rotation", "scale", "properties"});
        const json* id = member(value, "id");
        if (id == nullptr) {
            fail(where, "needs an \"id\"");
        }
        MapEntityDesc_t desc{.id = readUint32(*id, where + ".id")};
        if (desc.id == kNoMapEntity) {
            fail(where, "id 0 is not an id");
        }
        if (const json* className = member(value, "class")) {
            desc.className = readString(*className, where + ".class");
        }
        if (const json* name = member(value, "name")) {
            desc.name = readString(*name, where + ".name");
        }
        if (const json* parent = member(value, "parent")) {
            desc.parent = readUint32(*parent, where + ".parent");
        }
        if (const json* flags = member(value, "flags")) {
            desc.flags = readFlags(*flags, where + ".flags");
        }
        if (const json* translation = member(value, "translation")) {
            desc.transform.translation = readVec<glm::vec3>(*translation, where + ".translation");
        }
        if (const json* rotation = member(value, "rotation")) {
            const auto q = readVec<glm::vec4>(*rotation, where + ".rotation");
            desc.transform.rotation = glm::quat{q.w, q.x, q.y, q.z};
        }
        if (const json* scale = member(value, "scale")) {
            desc.transform.scale = readVec<glm::vec3>(*scale, where + ".scale");
        }
        if (m_map.add(desc) == kNoMapEntity) {
            fail(where, std::format("duplicate id {}", desc.id));
        }
        if (const json* properties = member(value, "properties")) {
            readProperties(desc.id, *properties, where + ".properties");
        }
    }

    void readProperties(MapId_t owner, const json& value, const std::string& where) {
        if (!value.is_object()) {
            fail(where, "must be an object");
        }
        for (const auto& item : value.items()) {  // the parser leaves each key once
            m_map.appendProperty(owner, m_map.intern(item.key()), readValue(item.value(), where + "." + item.key()));
        }
    }

    // Texts point into the JSON, arrays into m_ints / m_floats: the document copies them.
    MapValue_t readValue(const json& value, const std::string& where) {
        if (value.is_boolean()) {
            return value.get<bool>();
        }
        if (value.is_number_float()) {
            return value.get<float>();
        }
        if (value.is_number()) {
            return readInt(value, where);
        }
        if (value.is_string()) {
            return readString(value, where);
        }
        if (value.is_object() && value.size() == 1) {
            return readTagged(value.begin().key(), value.front(), where);
        }
        fail(where, "must be a bool, a number, a string or one of {\"vec2\" | \"vec3\" | \"vec4\" | \"color\" | \"entity\" | \"ints\" | "
                    "\"floats\": value}");
    }

    MapValue_t readTagged(const std::string& type, const json& value, const std::string& where) {
        if (type == "vec2") {
            return readVec<glm::vec2>(value, where);
        }
        if (type == "vec3") {
            return readVec<glm::vec3>(value, where);
        }
        if (type == "vec4") {
            return readVec<glm::vec4>(value, where);
        }
        if (type == "color") {
            return MapColor_t{readVec<glm::vec4>(value, where)};
        }
        if (type == "entity") {
            return MapRef_t{readUint32(value, where)};
        }
        if (type == "ints") {
            m_ints.clear();
            for (const json& item : arrayAt(value, where)) {
                m_ints.push_back(readInt(item, where));
            }
            return std::span<const int64_t>{m_ints};
        }
        if (type == "floats") {
            m_floats.clear();
            for (const json& item : arrayAt(value, where)) {
                m_floats.push_back(readFloat(item, where));
            }
            return std::span<const float>{m_floats};
        }
        fail(where, "unknown value type \"" + type + "\"");
    }

    void readChunk(const json& value, const std::string& where) {
        expectObject(value, where, {"name", "version", "data"});
        const json* name = member(value, "name");
        const json* version = member(value, "version");
        const json* data = member(value, "data");
        if (name == nullptr || version == nullptr || data == nullptr) {
            fail(where, "needs \"name\", \"version\" and \"data\"");
        }
        std::optional<std::vector<uint8_t>> bytes = fromBase64(readString(*data, where + ".data"));
        if (!bytes) {
            fail(where + ".data", "is not base64");
        }
        MapChunk_t chunk{.name = std::string{readString(*name, where + ".name")}, .version = readUint32(*version, where + ".version"),
                         .bytes = std::move(*bytes)};
        if (!m_chunkNames.insert(chunk.name).second) {
            fail(where, "chunk \"" + chunk.name + "\" twice");
        }
        m_map.appendChunk(std::move(chunk));
    }

    CMapDocument& m_map;
    std::unordered_set<std::string> m_chunkNames;
    std::vector<int64_t> m_ints;
    std::vector<float> m_floats;
};

}  // namespace

Bytes_t writeJson(const CMapDocument& map) {
    for (const MapProblem_t& problem : map.validate()) {
        if (problem.type == EMapProblem::kNotFinite) {
            return std::unexpected("JSON cannot hold it: " + problem.text);
        }
    }
    json file = json::object();
    file["format"] = kFormatName;
    file["version"] = kVersion;
    file["nextId"] = map.nextId();
    if (!map.properties(kMapItself).empty()) {
        file["properties"] = propertiesToJson(map, map.properties(kMapItself));
    }
    json entities = json::array();
    for (const MapEntity_t& entity : map.entities()) {
        entities.push_back(entityToJson(map, entity));
    }
    file["entities"] = std::move(entities);
    if (!map.chunks().empty()) {
        json chunks = json::array();
        for (const MapChunk_t& chunk : map.chunks()) {
            json object = json::object();
            object["name"] = chunk.name;
            object["version"] = chunk.version;
            object["data"] = toBase64(chunk.bytes);
            chunks.push_back(std::move(object));
        }
        file["chunks"] = std::move(chunks);
    }
    try {
        std::string text;
        print(file, 0, text);
        text += '\n';
        return std::vector<uint8_t>(text.begin(), text.end());
    } catch (const json::exception& error) {  // text that is not UTF-8
        return std::unexpected(std::string{"JSON cannot hold it: "} + error.what());
    }
}

Document_t readJson(std::span<const uint8_t> bytes) {
    try {
        const json file = json::parse(bytes.begin(), bytes.end());
        auto map = std::make_unique<CMapDocument>();
        CJsonReader{*map}.read(file);
        return map;
    } catch (const json::exception& error) {  // names the line and column
        return std::unexpected(std::string{"not valid JSON: "} + error.what());
    } catch (const ReadError_t& error) {
        return std::unexpected(error.text);
    }
}

}  // namespace zigzag::map_format
