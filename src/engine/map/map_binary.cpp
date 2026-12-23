#include "engine/interface/wire.hpp"
#include "engine/map/map_formats.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <unordered_set>

// Layout: docs/map.md. Every number is little-endian, floats are their IEEE 754 bits.
namespace zigzag::map_format {
namespace {

using wire::CReader;
using wire::put;
using Bytes = std::vector<uint8_t>;

constexpr std::array<uint8_t, 4> kMagic{'Z', 'Z', 'M', 'P'};
constexpr uint32_t kVersion = 1;
constexpr uint32_t kCodecPlain = 0;
constexpr uint32_t kCodecLast = static_cast<uint32_t>(ECompression::kBrotli) + 1;
constexpr std::size_t kHeaderSize = 4 + 4 + 4 + 8 + 8 + 8;

// The fewest bytes one item can take: a count larger than the bytes left could hold is refused before any allocation.
constexpr std::size_t kMinName = 4;
constexpr std::size_t kMinProperty = 4 + 1 + 1;
constexpr std::size_t kMinEntity = 5 * 4 + 10 * 4 + 4;
constexpr std::size_t kMinChunk = 4 + 4 + 8;

// FNV-1a 64: detects corruption, nothing more (not a security measure).
uint64_t fnv1a(std::span<const uint8_t> bytes) {
    uint64_t hash = 14695981039346656037ull;
    for (const uint8_t byte : bytes) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

// --- writing ---

void putFloat(Bytes& out, float value) {
    put<uint32_t>(out, std::bit_cast<uint32_t>(value));
}

template <typename Vec>
void putVec(Bytes& out, const Vec& vec) {
    for (glm::length_t i = 0; i < vec.length(); ++i) {
        putFloat(out, vec[i]);
    }
}

// [u32 length][characters]
void putString(Bytes& out, std::string_view text) {
    put<uint32_t>(out, static_cast<uint32_t>(text.size()));
    out.insert(out.end(), text.begin(), text.end());
}

struct ValueWriter_t {
    Bytes& out;
    void operator()(bool value) const { put<uint8_t>(out, value ? 1 : 0); }
    void operator()(int64_t value) const { put<uint64_t>(out, static_cast<uint64_t>(value)); }
    void operator()(float value) const { putFloat(out, value); }
    void operator()(const glm::vec2& value) const { putVec(out, value); }
    void operator()(const glm::vec3& value) const { putVec(out, value); }
    void operator()(const glm::vec4& value) const { putVec(out, value); }
    void operator()(const MapColor_t& value) const { putVec(out, value.rgba); }
    void operator()(std::string_view value) const { putString(out, value); }
    void operator()(const MapRef_t& value) const { put<uint32_t>(out, value.entity); }
    void operator()(std::span<const int64_t> values) const {
        put<uint32_t>(out, static_cast<uint32_t>(values.size()));
        for (const int64_t value : values) {
            (*this)(value);
        }
    }
    void operator()(std::span<const float> values) const {
        put<uint32_t>(out, static_cast<uint32_t>(values.size()));
        for (const float value : values) {
            putFloat(out, value);
        }
    }
};

// The names the file needs, numbered in the order they are first used.
class CNameTable {
public:
    explicit CNameTable(const CMapDocument& map) : m_map(map) {}

    uint32_t number(MapName_t name) {
        const auto [at, added] = m_numbers.emplace(name, static_cast<uint32_t>(m_names.size()));
        if (added) {
            m_names.push_back(name);
        }
        return at->second;
    }
    void write(Bytes& out) const {
        put<uint32_t>(out, static_cast<uint32_t>(m_names.size()));
        for (const MapName_t name : m_names) {
            putString(out, m_map.text(name));
        }
    }

private:
    const CMapDocument& m_map;
    std::unordered_map<MapName_t, uint32_t> m_numbers;
    std::vector<MapName_t> m_names;
};

void putProperties(Bytes& out, std::span<const MapProperty_t> properties, CNameTable& names) {
    put<uint32_t>(out, static_cast<uint32_t>(properties.size()));
    for (const MapProperty_t& property : properties) {
        put<uint32_t>(out, names.number(property.key));
        put<uint8_t>(out, static_cast<uint8_t>(typeOf(property.value)));
        std::visit(ValueWriter_t{out}, property.value);
    }
}

Bytes writeBody(const CMapDocument& map) {
    CNameTable names{map};
    Bytes content;  // after the names, which are known only once it is written
    put<uint32_t>(content, map.nextId());
    putProperties(content, map.properties(kMapItself), names);
    put<uint32_t>(content, static_cast<uint32_t>(map.entities().size()));
    for (const MapEntity_t& entity : map.entities()) {
        put<uint32_t>(content, entity.id);
        put<uint32_t>(content, entity.parent);
        put<uint32_t>(content, names.number(entity.className));
        put<uint32_t>(content, names.number(entity.name));
        put<uint32_t>(content, entity.flags);
        const glm::quat& q = entity.transform.rotation;
        putVec(content, entity.transform.translation);
        putVec(content, glm::vec4{q.x, q.y, q.z, q.w});
        putVec(content, entity.transform.scale);
        putProperties(content, map.properties(entity), names);
    }
    put<uint32_t>(content, static_cast<uint32_t>(map.chunks().size()));
    for (const MapChunk_t& chunk : map.chunks()) {
        putString(content, chunk.name);
        put<uint32_t>(content, chunk.version);
        put<uint64_t>(content, chunk.bytes.size());
        wire::putBytes(content, chunk.bytes);
    }
    Bytes body;
    names.write(body);
    wire::putBytes(body, content);
    return body;
}

// --- reading ---

std::size_t remaining(CReader reader) {  // a copy: the caller's reader does not move
    return reader.rest().size();
}

// Reads the body into a document. The first thing that is wrong sticks in m_error and stops every loop.
class CBodyReader {
public:
    CBodyReader(std::span<const uint8_t> body, CMapDocument& map) : m_reader(body), m_map(map) {}

    // The reason the body is refused; empty when it was read whole.
    std::string read() {
        readNames();
        const auto nextId = m_reader.take<uint32_t>();
        readProperties(kMapItself);
        readEntities();
        m_map.raiseNextId(nextId);
        readChunks();
        if (ok() && remaining(m_reader) != 0) {
            fail("bytes after the end of the document");
        }
        return m_error;
    }

private:
    bool ok() {
        if (m_error.empty() && !m_reader.ok()) {
            m_error = "the document stops early";
        }
        return m_error.empty();
    }
    void fail(std::string error) {
        if (ok()) {
            m_error = std::move(error);
        }
    }

    // A count of items of at least itemSize bytes; 0 and an error when that many cannot follow.
    uint32_t count(std::size_t itemSize, std::string_view what) {
        const auto value = m_reader.take<uint32_t>();
        if (value > remaining(m_reader) / itemSize) {
            fail(std::format("{} {} do not fit in the file", value, what));
            return 0;
        }
        return value;
    }
    float number() { return std::bit_cast<float>(m_reader.take<uint32_t>()); }
    template <typename Vec>
    Vec vec() {
        Vec result{};
        for (glm::length_t i = 0; i < Vec::length(); ++i) {
            result[i] = number();
        }
        return result;
    }
    std::string_view string() {
        const std::span<const uint8_t> bytes = m_reader.takeBytes(m_reader.take<uint32_t>());
        return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
    }
    // An index into the file's names.
    MapName_t name() {
        const auto index = m_reader.take<uint32_t>();
        if (index >= m_names.size()) {
            fail(std::format("name {} of {}", index, m_names.size()));
            return kEmptyMapName;
        }
        return m_names[index];
    }

    void readNames() {
        const uint32_t names = count(kMinName, "names");
        m_names.reserve(names);
        for (uint32_t i = 0; i < names && ok(); ++i) {
            m_names.push_back(m_map.intern(string()));
        }
        m_lastOwner.resize(m_names.empty() ? 0 : std::ranges::max(m_names) + 1, 0);
    }

    // Texts point into the file, arrays into m_ints / m_floats: the document copies them.
    MapValue_t value() {
        const auto type = m_reader.take<uint8_t>();
        switch (static_cast<EMapValue>(type)) {
            case EMapValue::kBool: {
                const auto flag = m_reader.take<uint8_t>();
                if (flag > 1) {
                    fail("a bool that is neither 0 nor 1");
                }
                return flag == 1;
            }
            case EMapValue::kInt: return static_cast<int64_t>(m_reader.take<uint64_t>());
            case EMapValue::kFloat: return number();
            case EMapValue::kVec2: return vec<glm::vec2>();
            case EMapValue::kVec3: return vec<glm::vec3>();
            case EMapValue::kVec4: return vec<glm::vec4>();
            case EMapValue::kColor: return MapColor_t{vec<glm::vec4>()};
            case EMapValue::kString: return string();
            case EMapValue::kEntity: return MapRef_t{m_reader.take<uint32_t>()};
            case EMapValue::kInts:
                m_ints.resize(count(sizeof(int64_t), "integers"));
                std::ranges::generate(m_ints, [this] { return static_cast<int64_t>(m_reader.take<uint64_t>()); });
                return std::span<const int64_t>{m_ints};
            case EMapValue::kFloats:
                m_floats.resize(count(sizeof(float), "floats"));
                std::ranges::generate(m_floats, [this] { return number(); });
                return std::span<const float>{m_floats};
        }
        fail(std::format("unknown property type {}", type));
        return false;
    }

    void readProperties(MapId_t owner) {
        const uint32_t properties = count(kMinProperty, "properties");
        ++m_owner;
        for (uint32_t i = 0; i < properties && ok(); ++i) {
            const MapName_t key = name();
            const MapValue_t read = value();
            if (!ok()) {
                return;
            }
            if (m_lastOwner[key] == m_owner) {
                fail(std::format("entity {}: property '{}' twice", owner, m_map.text(key)));
                return;
            }
            m_lastOwner[key] = m_owner;
            m_map.appendProperty(owner, key, read);
        }
    }

    void readEntities() {
        const uint32_t entities = count(kMinEntity, "entities");
        for (uint32_t i = 0; i < entities && ok(); ++i) {
            MapEntityDesc_t desc{.id = m_reader.take<uint32_t>(), .parent = m_reader.take<uint32_t>()};
            desc.className = m_map.text(name());
            desc.name = m_map.text(name());
            desc.flags = m_reader.take<uint32_t>();
            desc.transform.translation = vec<glm::vec3>();
            const auto q = vec<glm::vec4>();
            desc.transform.rotation = glm::quat{q.w, q.x, q.y, q.z};
            desc.transform.scale = vec<glm::vec3>();
            if (!ok()) {
                return;
            }
            if (desc.id == kNoMapEntity) {
                fail(std::format("entities[{}]: id 0 is not an id", i));
            } else if (m_map.add(desc) == kNoMapEntity) {
                fail(std::format("entities[{}]: duplicate id {}", i, desc.id));
            }
            readProperties(desc.id);
        }
    }

    void readChunks() {
        const uint32_t chunks = count(kMinChunk, "chunks");
        std::unordered_set<std::string> seen;
        for (uint32_t i = 0; i < chunks && ok(); ++i) {
            MapChunk_t chunk{.name = std::string{string()}, .version = m_reader.take<uint32_t>()};
            const auto size = m_reader.take<uint64_t>();
            const std::span<const uint8_t> bytes = m_reader.takeBytes(size);
            if (!ok()) {
                return;
            }
            if (!seen.insert(chunk.name).second) {
                fail(std::format("chunk '{}' twice", chunk.name));
            }
            chunk.bytes.assign(bytes.begin(), bytes.end());
            m_map.appendChunk(std::move(chunk));
        }
    }

    CReader m_reader;
    CMapDocument& m_map;
    std::string m_error;
    std::vector<MapName_t> m_names;      // the file's number -> the document's
    std::vector<uint32_t> m_lastOwner;   // per name: the last owner (counted) that had it as a key
    uint32_t m_owner = 0;
    std::vector<int64_t> m_ints;
    std::vector<float> m_floats;
};

}  // namespace

bool isBinary(std::span<const uint8_t> bytes) {
    return bytes.size() >= kMagic.size() && std::ranges::equal(bytes.first(kMagic.size()), kMagic);
}

Bytes_t writeBinary(const CMapDocument& map, const ICompression* compression, const MapSaveOptions_t& options) {
    const Bytes body = writeBody(map);
    Bytes packed;
    uint32_t codec = kCodecPlain;
    if (options.codec) {
        if (compression == nullptr) {
            return std::unexpected(std::string{"a codec is asked for and no compression was handed in (setCompression)"});
        }
        CompressionResult_t result = compression->compress(*options.codec, body, options.level);
        if (!result) {
            return std::unexpected("cannot compress: " + result.error());
        }
        if (result->size() < body.size()) {
            packed = std::move(*result);
            codec = static_cast<uint32_t>(*options.codec) + 1;
        }
    }
    const Bytes& stored = codec == kCodecPlain ? body : packed;
    Bytes out;
    out.reserve(kHeaderSize + stored.size());
    wire::putBytes(out, kMagic);
    put<uint32_t>(out, kVersion);
    put<uint32_t>(out, codec);
    put<uint64_t>(out, body.size());
    put<uint64_t>(out, stored.size());
    put<uint64_t>(out, fnv1a(stored));
    wire::putBytes(out, stored);
    return out;
}

Document_t readBinary(std::span<const uint8_t> bytes, const ICompression* compression, uint64_t maxBytes) {
    if (!isBinary(bytes)) {
        return std::unexpected(std::string{"not a binary map"});
    }
    CReader header{bytes.subspan(kMagic.size())};
    const auto version = header.take<uint32_t>();
    const auto codec = header.take<uint32_t>();
    const auto bodySize = header.take<uint64_t>();
    const auto storedSize = header.take<uint64_t>();
    const auto checksum = header.take<uint64_t>();
    if (!header.ok()) {
        return std::unexpected(std::string{"truncated header"});
    }
    if (version != kVersion) {
        return std::unexpected(std::format("format version {}, this engine reads {}", version, kVersion));
    }
    const std::span<const uint8_t> stored = header.rest();
    if (stored.size() != storedSize) {
        return std::unexpected(std::format("{} bytes where the header says {} (truncated or damaged)", stored.size(), storedSize));
    }
    if (fnv1a(stored) != checksum) {
        return std::unexpected(std::string{"checksum mismatch (damaged)"});
    }
    if (codec > kCodecLast) {
        return std::unexpected(std::format("unknown codec {}", codec));
    }
    if (bodySize > maxBytes) {
        return std::unexpected(std::format("the document has {} bytes, more than the limit of {}", bodySize, maxBytes));
    }
    std::span<const uint8_t> body = stored;
    Bytes unpacked;
    if (codec != kCodecPlain) {
        if (compression == nullptr) {
            return std::unexpected(std::string{"compressed, and no compression was handed in (setCompression)"});
        }
        CompressionResult_t result = compression->decompress(static_cast<ECompression>(codec - 1), stored, static_cast<std::size_t>(bodySize));
        if (!result) {
            return std::unexpected("cannot decompress: " + result.error());
        }
        unpacked = std::move(*result);
        body = unpacked;
    }
    if (body.size() != bodySize) {
        return std::unexpected(std::string{"the document's size does not match the header (damaged)"});
    }
    auto map = std::make_unique<CMapDocument>();
    if (std::string error = CBodyReader{body, *map}.read(); !error.empty()) {
        return std::unexpected("damaged: " + error);
    }
    return map;
}

}  // namespace zigzag::map_format
