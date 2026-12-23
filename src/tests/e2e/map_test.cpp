#include "engine/interface/i_compression.hpp"
#include "engine/interface/i_map.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/map_spawn.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <tuple>

namespace {

using namespace zigzag;
namespace fs = std::filesystem;
using Bytes_t = std::vector<uint8_t>;

// Compares what two documents say, not how they store it (name numbers may differ).
void expectSameProperties(const IMapDocument& a, const IMapDocument& b, MapId_t owner) {
    const std::span<const MapProperty_t> left = a.properties(owner);
    const std::span<const MapProperty_t> right = b.properties(owner);
    ASSERT_EQ(left.size(), right.size()) << "owner " << owner;
    for (std::size_t i = 0; i < left.size(); ++i) {
        EXPECT_EQ(a.text(left[i].key), b.text(right[i].key));
        ASSERT_EQ(typeOf(left[i].value), typeOf(right[i].value)) << a.text(left[i].key);
        std::visit(
            [&]<typename T>(const T& value) {
                const T& other = std::get<T>(right[i].value);
                if constexpr (requires { value == other; }) {
                    EXPECT_TRUE(value == other) << a.text(left[i].key);
                } else {
                    EXPECT_TRUE(std::ranges::equal(value, other)) << a.text(left[i].key);
                }
            },
            left[i].value);
    }
}

void expectSame(const IMapDocument& a, const IMapDocument& b) {
    ASSERT_EQ(a.entities().size(), b.entities().size());
    expectSameProperties(a, b, kMapItself);
    for (std::size_t i = 0; i < a.entities().size(); ++i) {
        const MapEntity_t& left = a.entities()[i];
        const MapEntity_t& right = b.entities()[i];
        EXPECT_EQ(left.id, right.id);
        EXPECT_EQ(left.parent, right.parent);
        EXPECT_EQ(a.text(left.className), b.text(right.className));
        EXPECT_EQ(a.text(left.name), b.text(right.name));
        EXPECT_EQ(left.flags, right.flags);
        EXPECT_EQ(left.transform.translation, right.transform.translation);
        EXPECT_EQ(left.transform.rotation, right.transform.rotation);
        EXPECT_EQ(left.transform.scale, right.transform.scale);
        expectSameProperties(a, b, left.id);
    }
    ASSERT_EQ(a.chunks().size(), b.chunks().size());
    for (std::size_t i = 0; i < a.chunks().size(); ++i) {
        EXPECT_EQ(a.chunks()[i].name, b.chunks()[i].name);
        EXPECT_EQ(a.chunks()[i].version, b.chunks()[i].version);
        EXPECT_EQ(a.chunks()[i].bytes, b.chunks()[i].bytes);
    }
}

[[nodiscard]] std::span<const uint8_t> bytesOf(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

class Map : public testing::Test {
protected:
    void SetUp() override {
        maps = e2e::interfaceOf<IMap>("map", kMapInterface);
        ASSERT_NE(maps, nullptr);
        maps->setCompression(nullptr);
        map = maps->create();
        ASSERT_NE(map, nullptr);
    }

    void TearDown() override {
        if (maps != nullptr) {
            maps->setCompression(nullptr);  // the instance is shared by every test
        }
    }

    // Every value type, a hierarchy whose child comes first, game flags and chunks.
    void fill() const {
        map->setProperty(kMapItself, "title", "Old \"castle\"\n\xC3\xA7");
        map->setProperty(kMapItself, "gravity", -9.81f);
        map->add({.id = 7, .className = "lever", .name = "left", .parent = 3,
                  .transform = {.translation = {0.1f, 2.0f, -3.5f}, .rotation = {0.5f, 0.5f, -0.5f, 0.5f}, .scale = {1.0f, 2.0f, 0.3f}},
                  .flags = kMapReplicated | kMapInteractive | (kMapFirstGameFlag << 3)});
        map->add({.id = 3, .className = "door"});
        map->setProperty(7, "on", true);
        map->setProperty(7, "count", int64_t{-9007199254740993});
        map->setProperty(7, "whole", 2.0f);
        map->setProperty(7, "uv", glm::vec2{0.1f, 0.2f});
        map->setProperty(7, "axis", glm::vec3{0.0f, 1.0f, 0.0f});
        map->setProperty(7, "plane", glm::vec4{1.0f, 2.0f, 3.0f, 4.0f});
        map->setProperty(7, "tint", MapColor_t{{0.25f, 0.5f, 0.75f, 1.0f}});
        map->setProperty(7, "opens", MapRef_t{3});
        map->setProperty(7, "text", "hello");
        map->setProperty(7, "empty", "");
        map->setProperty(7, "ids", std::span<const int64_t>{kInts});
        map->setProperty(7, "curve", std::span<const float>{kFloats});
        map->setProperty(3, "none", std::span<const float>{});
        map->setChunk("terrain", 4, {0, 1, 2, 253, 254, 255, 0});
        map->setChunk("navmesh", 0, {});
    }

    [[nodiscard]] Bytes_t encoded(const MapSaveOptions_t& options = {}) const {
        auto bytes = maps->encode(*map, options);
        EXPECT_TRUE(bytes.has_value()) << bytes.error();
        return bytes ? *bytes : Bytes_t{};
    }

    // The reason text is refused as a map; empty when it loads.
    [[nodiscard]] std::string refusal(std::span<const uint8_t> bytes, const MapLoadOptions_t& options = {}) const {
        const MapResult_t result = maps->decode(bytes, options);
        return result ? std::string{} : result.error();
    }
    [[nodiscard]] std::string refusalOf(const std::string& members) const {
        return refusal(bytesOf("{\"format\": \"zigzag-map\", \"version\": 1, " + members + "}"));
    }

    static constexpr std::array<int64_t, 3> kInts{1, -2, std::numeric_limits<int64_t>::max()};
    static constexpr std::array<float, 3> kFloats{0.1f, -1e-20f, 3e30f};
    static constexpr MapSaveOptions_t kBinary{.format = EMapFormat::kBinary};

    IMap* maps = nullptr;
    MapPtr_t map;
};

// --- the document ---

TEST_F(Map, EntitiesKeepTheirIdsAndIdsAreNotReused) {
    EXPECT_EQ(map->add({.className = "a"}), 1u);
    EXPECT_EQ(map->add({.id = 10, .className = "a"}), 10u);
    EXPECT_EQ(map->add({.id = 10, .className = "b"}), kNoMapEntity);  // taken
    const MapId_t last = map->add({.className = "a"});
    EXPECT_EQ(last, 11u);
    EXPECT_EQ(map->remove(std::array{last}), 1u);
    EXPECT_EQ(map->find(last), nullptr);

    for (const MapSaveOptions_t& options : {MapSaveOptions_t{}, kBinary}) {
        MapResult_t loaded = maps->decode(encoded(options));
        ASSERT_TRUE(loaded.has_value()) << loaded.error();
        EXPECT_EQ((*loaded)->add({}), 12u);  // a deleted id does not come back, not even after a load
    }
}

TEST_F(Map, TheLastIdCanBeUsedOnce) {
    constexpr MapId_t kLast = std::numeric_limits<MapId_t>::max();
    EXPECT_EQ(map->add({.id = kLast}), kLast);
    EXPECT_EQ(map->add({}), kNoMapEntity);
    EXPECT_EQ(map->add({.id = 5}), 5u);
}

TEST_F(Map, ClassQueriesFollowChanges) {
    for (int i = 0; i < 6; ++i) {
        map->add({.className = i % 2 == 0 ? "tree" : "rock"});
    }
    const auto ids = [&](std::string_view className) {
        std::vector<MapId_t> result;
        for (const uint32_t index : map->ofClass(className)) {
            result.push_back(map->entities()[index].id);
        }
        return result;
    };
    EXPECT_EQ(ids("tree"), (std::vector<MapId_t>{1, 3, 5}));
    EXPECT_TRUE(ids("cloud").empty());
    EXPECT_TRUE(map->setClass(4, "tree"));
    EXPECT_FALSE(map->setClass(40, "tree"));
    EXPECT_EQ(ids("tree"), (std::vector<MapId_t>{1, 3, 4, 5}));
    EXPECT_EQ(ids("rock"), (std::vector<MapId_t>{2, 6}));
    map->remove(std::array<MapId_t, 2>{1, 2});
    EXPECT_EQ(ids("tree"), (std::vector<MapId_t>{3, 4, 5}));
    EXPECT_EQ(ids("rock"), (std::vector<MapId_t>{6}));
}

TEST_F(Map, PropertiesAreReplacedTypedAndRemoved) {
    const MapId_t a = map->add({});
    const MapId_t b = map->add({});
    map->setProperty(a, "x", 1.5f);
    map->setProperty(b, "x", int64_t{2});
    map->setProperty(a, "y", "text");  // a's properties are no longer last
    map->setProperty(a, "x", "now a text");

    EXPECT_EQ(maps::valueOr<std::string_view>(map->property(a, "x"), ""), "now a text");
    EXPECT_EQ(maps::valueOr(map->property(a, "x"), 7.0f), 7.0f);  // another type
    EXPECT_EQ(maps::valueOr(map->property(b, "x"), 7.0f), 2.0f);  // a whole number is fine for a float
    EXPECT_EQ(map->property(a, "z"), nullptr);
    EXPECT_EQ(map->properties(a).size(), 2u);
    EXPECT_FALSE(map->setProperty(99, "x", true));

    // A value read from the document can be written back into it.
    map->setProperty(b, "copy", *map->property(a, "x"));
    map->setProperty(a, "x", std::get<std::string_view>(*map->property(a, "x")).substr(4));
    EXPECT_EQ(maps::valueOr<std::string_view>(map->property(a, "x"), ""), "a text");
    EXPECT_EQ(maps::valueOr<std::string_view>(map->property(b, "copy"), ""), "now a text");

    EXPECT_TRUE(map->removeProperty(a, "x"));
    EXPECT_FALSE(map->removeProperty(a, "x"));
    EXPECT_EQ(maps::valueOr<std::string_view>(map->property(a, "y"), ""), "text");
}

TEST_F(Map, ManyChangesKeepEveryValue) {
    constexpr MapId_t kCount = 50;
    for (MapId_t id = 1; id <= kCount; ++id) {
        map->add({.id = id});
    }
    for (int round = 0; round < 200; ++round) {
        for (MapId_t id = 1; id <= kCount; ++id) {
            map->setProperty(id, "k" + std::to_string(round % 7), std::string(static_cast<std::size_t>(round), static_cast<char>('a' + id % 26)));
            if (round % 5 == 4) {
                map->removeProperty(id, "k3");
            }
        }
    }
    for (MapId_t id = 1; id <= kCount; ++id) {
        EXPECT_EQ(map->property(id, "k3"), nullptr);  // set and removed in the last round
        EXPECT_EQ(maps::valueOr<std::string_view>(map->property(id, "k2"), ""), std::string(198, static_cast<char>('a' + id % 26)));
        EXPECT_EQ(maps::valueOr<std::string_view>(map->property(id, "k4"), ""), std::string(193, static_cast<char>('a' + id % 26)));
        EXPECT_EQ(map->properties(id).size(), 6u);
    }
}

TEST_F(Map, RemovingAnEntityRemovesWhatIsBelowIt) {
    map->add({.id = 1, .parent = 2});
    map->add({.id = 2, .parent = 3});
    map->add({.id = 3});
    map->add({.id = 4});
    map->setProperty(4, "kept", "yes");
    EXPECT_EQ(map->remove(std::array<MapId_t, 2>{3, 77}), 3u);
    ASSERT_EQ(map->entities().size(), 1u);
    EXPECT_EQ(map->entities()[0].id, 4u);
    EXPECT_EQ(maps::valueOr<std::string_view>(map->property(4, "kept"), ""), "yes");
}

// --- formats ---

TEST_F(Map, RoundTripsInBothFormats) {
    fill();
    ASSERT_TRUE(map->validate().empty());
    for (const MapSaveOptions_t& options : {MapSaveOptions_t{}, kBinary}) {
        const Bytes_t bytes = encoded(options);
        const MapResult_t loaded = maps->decode(bytes);
        ASSERT_TRUE(loaded.has_value()) << loaded.error();
        expectSame(*map, **loaded);
        EXPECT_EQ(*maps->encode(**loaded, options), bytes);  // saving again changes nothing
    }
    // From one format to the other and back.
    const MapResult_t shipped = maps->decode(encoded(kBinary));
    const MapResult_t edited = maps->decode(*maps->encode(**shipped));
    ASSERT_TRUE(edited.has_value()) << edited.error();
    expectSame(*map, **edited);
}

TEST_F(Map, AnEmptyMapRoundTrips) {
    for (const MapSaveOptions_t& options : {MapSaveOptions_t{}, kBinary}) {
        const MapResult_t loaded = maps->decode(encoded(options));
        ASSERT_TRUE(loaded.has_value()) << loaded.error();
        EXPECT_TRUE((*loaded)->entities().empty());
    }
}

TEST_F(Map, JsonIsReadable) {
    map->add({.id = 2, .className = "lamp", .transform = {.translation = {0.1f, 0.0f, 2.0f}}, .flags = kMapReplicated | (1u << 20)});
    map->setProperty(2, "tint", MapColor_t{});
    const Bytes_t bytes = encoded();
    EXPECT_EQ(std::string(bytes.begin(), bytes.end()), R"({
  "format": "zigzag-map",
  "version": 1,
  "nextId": 3,
  "entities": [
    {
      "id": 2,
      "class": "lamp",
      "flags": ["replicated", 20],
      "translation": [0.1, 0.0, 2.0],
      "properties": {"tint": {"color": [1.0, 1.0, 1.0, 1.0]}}
    }
  ]
}
)");
}

TEST_F(Map, CompressionIsOptional) {
    fill();
    map->setChunk("terrain", 1, Bytes_t(100000, 9));
    const MapSaveOptions_t packed{.format = EMapFormat::kBinary, .codec = ECompression::kZstd};
    EXPECT_FALSE(maps->encode(*map, packed).has_value());  // nothing handed in

    auto* compression = e2e::interfaceOf<ICompression>("compression", kCompressionInterface);
    ASSERT_NE(compression, nullptr);
    maps->setCompression(compression);
    const Bytes_t bytes = encoded(packed);
    EXPECT_LT(bytes.size(), 10000u);
    const MapResult_t loaded = maps->decode(bytes);
    ASSERT_TRUE(loaded.has_value()) << loaded.error();
    expectSame(*map, **loaded);
    EXPECT_NE(refusal(bytes, {.maxBytes = 50000}).find("limit"), std::string::npos);

    maps->setCompression(nullptr);
    EXPECT_NE(refusal(bytes).find("setCompression"), std::string::npos);
}

TEST_F(Map, DamagedBinaryIsRefused) {
    fill();
    const Bytes_t good = encoded(kBinary);
    for (std::size_t size = 0; size < good.size(); ++size) {
        EXPECT_NE(refusal(std::span{good}.first(size)), "") << "cut at " << size;
    }
    for (std::size_t at = 0; at < good.size(); ++at) {
        Bytes_t bad = good;
        bad[at] ^= 0x41;
        EXPECT_NE(refusal(bad), "") << "changed at " << at;
    }
    Bytes_t longer = good;
    longer.push_back(0);
    EXPECT_NE(refusal(longer), "");
}

// A checksum only stops accidents: with a matching one, every count and index is still checked. Whatever still reads
// as a document must be a sound one.
TEST_F(Map, WrongContentBehindAValidChecksumIsHandled) {
    fill();
    const Bytes_t good = encoded(kBinary);
    constexpr std::size_t kChecksumAt = 28;
    constexpr std::size_t kBodyAt = 36;
    int refused = 0;
    for (std::size_t at = kBodyAt; at < good.size(); ++at) {
        for (const uint8_t value : {uint8_t{0x00}, uint8_t{0x7F}, uint8_t{0xFF}}) {
            Bytes_t bad = good;
            bad[at] = value;
            uint64_t hash = 14695981039346656037ull;
            for (const uint8_t byte : std::span{bad}.subspan(kBodyAt)) {
                hash = (hash ^ byte) * 1099511628211ull;
            }
            for (std::size_t i = 0; i < 8; ++i) {
                bad[kChecksumAt + i] = static_cast<uint8_t>(hash >> (8 * i));
            }
            const MapResult_t result = maps->decode(bad);
            if (result) {
                EXPECT_TRUE((*result)->validate().empty());
            } else {
                EXPECT_FALSE(result.error().empty());
                ++refused;
            }
        }
    }
    EXPECT_GT(refused, 100);
}

TEST_F(Map, WrongJsonIsRefusedWithThePlace) {
    EXPECT_NE(refusal({}), "");
    EXPECT_NE(refusal(bytesOf("{\n  \"format\": oops")).find("line 2"), std::string::npos);
    EXPECT_NE(refusal(bytesOf("{\"version\": 1}")).find("format"), std::string::npos);
    EXPECT_NE(refusal(bytesOf(R"({"format": "zigzag-map", "version": 2})")).find("version"), std::string::npos);

    EXPECT_EQ(refusalOf(R"("entities": [{"id": 1, "properties": {"n": 5, "f": 5.5}}])"), "");
    EXPECT_NE(refusalOf(R"("entities": [{"class": "a"}])").find("entities[0]"), std::string::npos);
    EXPECT_NE(refusalOf(R"("entities": [{"id": 1}, {"id": 1}])").find("duplicate id 1"), std::string::npos);
    EXPECT_NE(refusalOf(R"("entities": [{"id": -1}])"), "");
    EXPECT_NE(refusalOf(R"("entities": [{"id": 4294967296}])"), "");
    EXPECT_NE(refusalOf(R"("entities": [{"id": 1, "clas": "a"}])").find("clas"), std::string::npos);
    EXPECT_NE(refusalOf(R"("entities": [{"id": 1, "scale": [1, 2]}])").find("entities[0].scale"), std::string::npos);
    EXPECT_NE(refusalOf(R"("entities": [{"id": 1, "flags": ["replicatd"]}])"), "");
    EXPECT_NE(refusalOf(R"("properties": {"list": [1, 2]})").find("properties.list"), std::string::npos);
    EXPECT_NE(refusalOf(R"("properties": {"v": {"vec9": [1, 2]}})").find("vec9"), std::string::npos);
    EXPECT_NE(refusalOf(R"("chunks": [{"name": "a", "version": 1, "data": "@@@@"}])").find("base64"), std::string::npos);
    EXPECT_NE(refusalOf(R"("chunks": [{"name": "a", "version": 1, "data": ""}, {"name": "a", "version": 1, "data": ""}])"), "");
}

TEST_F(Map, WhatJsonCannotHoldIsAnErrorNotALoss) {
    map->add({.id = 1, .className = "\xFF\xFE"});
    EXPECT_FALSE(maps->encode(*map).has_value());
    EXPECT_TRUE(maps->encode(*map, kBinary).has_value());
    map->setClass(1, "a");
    map->setProperty(1, "x", std::numeric_limits<float>::infinity());
    EXPECT_FALSE(maps->encode(*map).has_value());
}

// --- validation ---

TEST_F(Map, ValidationNamesEveryProblem) {
    map->add({.id = 1, .className = "door", .name = "front", .parent = 50});
    map->add({.id = 2, .parent = 3});
    map->add({.id = 3, .parent = 2});
    map->add({.id = 4, .parent = 2});  // below the cycle, not in it
    map->add({.id = 5, .parent = 5});
    map->add({.id = 6, .transform = {.translation = {std::nanf(""), 0.0f, 0.0f}}});
    map->setProperty(1, "target", MapRef_t{60});
    map->setProperty(1, "nothing", MapRef_t{});
    map->setProperty(kMapItself, "start", MapRef_t{61});

    std::vector<std::tuple<EMapProblem, MapId_t, MapId_t>> found;
    for (const MapProblem_t& problem : map->validate()) {
        found.emplace_back(problem.type, problem.entity, problem.other);
    }
    EXPECT_EQ(found, (std::vector<std::tuple<EMapProblem, MapId_t, MapId_t>>{
                         {EMapProblem::kDanglingReference, kMapItself, 61},
                         {EMapProblem::kMissingParent, 1, 50},
                         {EMapProblem::kDanglingReference, 1, 60},
                         {EMapProblem::kNotFinite, 6, 0},
                         {EMapProblem::kParentCycle, 2, 3},
                         {EMapProblem::kParentCycle, 5, 5},
                     }));

    const Bytes_t bytes = encoded(kBinary);
    EXPECT_NE(refusal(bytes).find("entity 1 (door 'front'): parent 50 does not exist"), std::string::npos) << refusal(bytes);
    EXPECT_EQ(refusal(bytes, {.allowProblems = true}), "");  // an editor can open it
}

// --- files ---

TEST_F(Map, SavesAndLoadsThroughFiles) {
    IFiles* fileSystem = e2e::files();
    IThreads* threads = e2e::threads();
    ASSERT_NE(fileSystem, nullptr);
    ASSERT_NE(threads, nullptr);
    const fs::path root = fs::temp_directory_path() / "zigzag_map_test";
    fs::remove_all(root);
    const fs::path oldWriteRoot = fileSystem->writeRoot();
    ASSERT_TRUE(fileSystem->setWriteRoot(root));
    ASSERT_TRUE(fileSystem->mount(root, {.priority = 100}));

    fill();
    EXPECT_TRUE(maps->save(*map, "maps/castle.json").has_value());
    EXPECT_TRUE(maps->save(*map, "maps/castle.zzmap", kBinary).has_value());
    EXPECT_FALSE(maps->save(*map, "../castle.json").has_value());

    const MapResult_t loaded = maps->load("maps/castle.json");
    EXPECT_TRUE(loaded.has_value());
    if (loaded) {
        expectSame(*map, **loaded);
    }
    EXPECT_FALSE(maps->load("maps/nowhere.json").has_value());

    std::array<MapResult_t, 2> results;
    const MapLoadedFn done = [](MapResult_t& result, void* user) { *static_cast<MapResult_t*>(user) = std::move(result); };
    maps->loadAsync("maps/castle.zzmap", {}, done, &results[0]);
    maps->loadAsync("maps/nowhere.zzmap", {}, done, &results[1]);
    threads->waitAll();
    EXPECT_EQ(*results[0], nullptr);  // nothing arrives before the main thread asks
    threads->pumpMain();
    EXPECT_TRUE(results[0].has_value() && *results[0] != nullptr);
    if (results[0].has_value() && *results[0] != nullptr) {
        expectSame(*map, **results[0]);
    }
    EXPECT_FALSE(results[1].has_value());

    fileSystem->unmount(root);
    if (!oldWriteRoot.empty()) {
        std::ignore = fileSystem->setWriteRoot(oldWriteRoot);
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
}

// --- spawning ---

TEST_F(Map, SpawnsParentsFirstWithTheFunctionOfTheClass) {
    map->add({.id = 1, .className = "wheel", .parent = 2});
    map->add({.id = 2, .className = "car", .parent = 3});
    map->add({.id = 3, .className = "road"});
    map->add({.id = 4, .className = "car"});

    std::vector<std::pair<std::string, MapId_t>> calls;
    maps::CSpawner spawner;
    spawner.add("car", [&](const maps::Spawn_t& spawn) { calls.emplace_back("car", spawn.entity.id); });
    spawner.add("wheel", [&](const maps::Spawn_t& spawn) {
        EXPECT_EQ(spawn.worldEntity, kInvalidEntity);
        calls.emplace_back("wheel", spawn.entity.id);
    });
    spawner.add("not in this map", [&](const maps::Spawn_t&) { ADD_FAILURE(); });

    auto result = spawner.spawn(*map);
    ASSERT_TRUE(result.has_value()) << result.error();
    EXPECT_EQ(calls, (std::vector<std::pair<std::string, MapId_t>>{{"car", 2}, {"wheel", 1}, {"car", 4}}));
    EXPECT_EQ(result->spawned, 3u);
    EXPECT_EQ(result->unhandled, 1u);

    calls.clear();
    spawner.setFallback([&](const maps::Spawn_t& spawn) { calls.emplace_back("?", spawn.entity.id); });
    ASSERT_TRUE(spawner.spawn(*map).has_value());
    EXPECT_EQ(calls.front(), (std::pair<std::string, MapId_t>{"?", 3}));

    calls.clear();
    map->setParent(3, 1);
    EXPECT_FALSE(spawner.spawn(*map).has_value());  // a cycle
    map->setParent(3, 99);
    EXPECT_FALSE(spawner.spawn(*map).has_value());  // a missing parent
    EXPECT_TRUE(calls.empty());
}

TEST_F(Map, SpawnsIntoAWorld) {
    auto* factory = e2e::interfaceOf<IWorldFactory>("world", kWorldFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IWorld* world = factory->createWorld();
    map->add({.id = 8, .className = "wheel", .name = "front left", .parent = 9, .transform = {.translation = {1.0f, 0.0f, 0.0f}}});
    map->add({.id = 9, .className = "car", .transform = {.translation = {10.0f, 0.0f, 0.0f}, .scale = glm::vec3{2.0f}}});

    maps::CSpawner spawner;
    spawner.add("wheel", [&](const maps::Spawn_t& spawn) { world->makePawn(spawn.worldEntity); });
    const auto result = spawner.spawn(*map, world);
    ASSERT_TRUE(result.has_value()) << result.error();
    const EntityId_t wheel = result->worldEntities.at(8);
    const EntityId_t car = result->worldEntities.at(9);  // no function: still in the world, as the wheel's parent
    EXPECT_EQ(world->count(), 2u);
    EXPECT_EQ(world->parent(wheel), car);
    EXPECT_EQ(world->name(wheel), "front left");
    EXPECT_EQ(world->userData(wheel), 8u);
    EXPECT_NEAR(world->world(wheel)[3].x, 12.0f, 1e-4f);
    factory->destroyWorld(world);
}

// --- size ---

TEST_F(Map, HoldsManyEntities) {
    constexpr uint32_t kCount = 50000;
    for (uint32_t i = 0; i < kCount; ++i) {
        const MapId_t id = map->add({.className = i % 100 == 0 ? "door" : "tree", .parent = i});  // one chain, 50000 deep
        map->setProperty(id, "health", int64_t{i});
        map->setProperty(id, "label", "same for all");
    }
    for (const MapSaveOptions_t& options : {MapSaveOptions_t{}, kBinary}) {
        const MapResult_t loaded = maps->decode(encoded(options));
        ASSERT_TRUE(loaded.has_value()) << loaded.error();
        EXPECT_EQ((*loaded)->ofClass("door").size(), kCount / 100);
        EXPECT_EQ(maps::valueOr(((*loaded)->property(kCount, "health")), int64_t{0}), kCount - 1);
        EXPECT_EQ((*loaded)->parentsFirst().size(), kCount);
    }
}

}  // namespace
