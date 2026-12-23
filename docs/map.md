# Maps (`map.dll`, `Map001`)

Maps as data, for any game: entities with a class name, a transform and typed properties, map-level properties, and named binary chunks. The engine gives none of it a meaning; classes and keys it does not know survive load and save untouched. Optional: a game that builds its levels in code leaves the module out.

Interface: `src/engine/interface/i_map.hpp`; spawning: `src/engine/interface/map_spawn.hpp` (header-only). Implementation: `src/engine/map/` (`map_document.cpp` the document, `map_json.cpp` and `map_binary.cpp` the formats, `module.cpp` files and jobs).

## Using it

```cpp
auto* maps = mapModule.getInterface<zigzag::IMap>(zigzag::kMapInterface);
maps->setCompression(compression);                                   // optional: compressed binary maps

zigzag::MapPtr_t map = maps->create();                               // an editor or a tool
const zigzag::MapId_t door = map->add({.className = "door", .name = "front", .flags = zigzag::kMapReplicated});
map->setProperty(door, "speed", 2.5f);
map->setChunk("terrain", 1, bytes);
maps->save(*map, "maps/castle.json");                                                        // for editing
maps->save(*map, "maps/castle.zzmap", {.format = zigzag::EMapFormat::kBinary, .codec = zigzag::ECompression::kZstd});  // for shipping

zigzag::MapResult_t loaded = maps->load("maps/castle.zzmap");         // the game: the document, or the reason it was refused
maps->loadAsync("maps/castle.zzmap", {}, done, user);                 // the same on a job; done runs inside pumpMain()
```

`load` recognises the format by the file's first bytes, not by its name. Files are read from the mounts and written under the write root ([files.md](files.md)); `encode` / `decode` do the same in memory.

## The document (`IMapDocument`)

| Part | Use |
| --- | --- |
| Entities | `add`, `remove(ids)` (with everything below them), `find(id)`, `entities()`, `setClass` / `setName` / `setParent` / `setTransform` / `setFlags` |
| Properties | `setProperty(owner, key, value)`, `removeProperty`, `property(owner, key)`, `properties(owner)`; the owner `kMapItself` is the map. `maps::valueOr(map->property(id, "speed"), 5.0f)` reads with a default |
| Queries | `ofClass(name)`: indices into `entities()`; `parentsFirst()` |
| Names | class names, entity names and keys are interned: `intern`, `findName`, `text` |
| Chunks | `setChunk(name, version, bytes)`, `chunk(name)`, `chunks()`, `removeChunk`. Opaque bytes; the version is the owner's own number |
| Checks | `validate()` |

- **Ids** (`MapId_t`, 32 bits, never 0) are unique in the map and kept across save and load. The id of a deleted entity is not given to a new one, not even after a save and a load. The range is the same as `NetEntity_t`, so a game can use a map id as a network entity id; ids for entities made at run time must then come from a range the map does not use.
- **Flags:** `kMapReplicated` (its state is sent over the network) and `kMapInteractive` (players can act on it) are hints for the game, the engine does nothing with them. Bits 16 to 31 are the game's (`kMapFirstGameFlag`); unknown bits are kept.
- **Value types:** bool, int64, float, vec2, vec3, vec4, colour (`MapColor_t`), string, a reference to an entity (`MapRef_t`), arrays of int64 and of float.
- **2D** is the same: the layer in `translation.z`, rotation around Z, like [world.md](world.md).
- **Storage:** entities and properties are contiguous arrays (an entity's properties lie side by side), handed out as spans. Texts and arrays are views into the document. Everything handed out is valid until the next change. The index behind `ofClass` is kept up to date, so a query compares no strings.
- **Threads:** any number may read a document while nobody changes it. `IMap` itself is safe from any thread.

## Validation

`validate()` lists every missing parent, parent cycle, reference to an entity that does not exist, and NaN or infinity, each with a text such as `entity 12 (door 'front'): parent 50 does not exist`. Loading runs it and refuses the map if anything is found, unless `MapLoadOptions_t::allowProblems` is set (an editor opening a broken map). Duplicate ids, keys and chunk names cannot exist in a document, so a file with them is always refused (JSON: a key repeated inside one object is not detected, the last one wins). Saving does not validate: work in progress can be saved.

## Spawning (`maps::CSpawner`)

```cpp
zigzag::maps::CSpawner spawner;
spawner.add("door", [&](const zigzag::maps::Spawn_t& spawn) {
    // spawn.map, spawn.entity (id, transform, flags), spawn.worldEntity: build the game's own objects here
});
spawner.setFallback([](const zigzag::maps::Spawn_t& spawn) { /* a class nobody registered */ });
auto result = spawner.spawn(*map, world);   // world: an IWorld*, or nothing
```

- Every parent comes before its children; otherwise the order is the document's.
- With a world, every entity, handled or not, gets an `IWorld` entity (transform, parent, name, user data = map id) before its function is called; `result->worldEntities` maps ids to handles. `maps::createWorldEntity` does it for one.
- A missing or cyclic parent refuses the whole spawn before anything is called.
- The engine has no component system: a game with an ECS builds its components in its class functions.
- **Online:** the server and the clients load the same file and spawn it, so they agree on ids. For a `kMapReplicated` entity the server then sends state under its id; whether both ends loaded the same map is the game's to check (for example with a checksum in its connect data).

## JSON format (version 1)

```json
{
  "format": "zigzag-map",
  "version": 1,
  "nextId": 13,
  "properties": {"title": "Castle"},
  "entities": [
    {
      "id": 12,
      "class": "door",
      "name": "front",
      "parent": 3,
      "flags": ["replicated", "interactive", 16],
      "translation": [0.0, 1.5, 0.0],
      "rotation": [0.0, 0.0, 0.0, 1.0],
      "scale": [1.0, 1.0, 1.0],
      "properties": {
        "locked": true,
        "health": 100,
        "speed": 2.5,
        "opens": {"entity": 3}
      }
    }
  ],
  "chunks": [{"name": "terrain", "version": 4, "data": "AAEC"}]
}
```

- Only `format`, `version` and each entity's `id` are required. `rotation` is a quaternion, `[x, y, z, w]`. A flag is a name or a bit number.
- A plain value is a bool, a whole number (int64), a number with a point or an exponent (float) or a string. Any other type is named: `{"vec2": [..]}`, `vec3`, `vec4`, `color`, `entity`, `ints`, `floats`.
- Chunk data is base64. Large chunks make large files: keep them out of the JSON while editing if that hurts.
- Fields outside `properties` that the format does not know are errors, so a typo is not silently lost.
- NaN, infinities and text that is not UTF-8 cannot be written: `save` fails and says where.

## Binary format (version 1)

Every number is little-endian; floats are their IEEE 754 bits. A string is u32 length + bytes. The checksum is FNV-1a 64: it detects damage, it is not a security measure.

| Part | Layout |
| --- | --- |
| Header (36 bytes) | `"ZZMP"`, u32 version (1), u32 codec (0 = plain, 1 + `ECompression`), u64 body size, u64 stored size, u64 checksum of the stored bytes |
| Body (compressed as a whole when codec is not 0) | names, u32 next id (0 = none left), map properties, entities, chunks |
| Names | u32 count, strings. Everything below refers to a name by its index |
| Properties | u32 count; per property: u32 key, u8 type (`EMapValue`), value |
| Values | bool u8 (0 or 1); int i64; float f32; vectors and colour f32 each; string; entity u32; arrays u32 count + items |
| Entities | u32 count; per entity: u32 id, u32 parent, u32 class, u32 name, u32 flags, f32 translation[3], rotation[4] (x, y, z, w), scale[3], properties |
| Chunks | u32 count; per chunk: string name, u32 version, u64 size, bytes |

Refused, with a reason: a wrong magic, version or codec, a size or checksum that does not match, a count that cannot fit in the bytes left, a name index out of range, an unknown value type, a bool other than 0 and 1, duplicates, id 0, bytes left over, and a file or body larger than `MapLoadOptions_t::maxBytes` (default 1 GiB). A document is handed out whole or not at all.

## Tests

`src/tests/e2e/map_test.cpp`: ids, class queries, properties under many changes, round trips in and between both formats, compression, damaged and hostile files, JSON errors, validation, files and async loading, spawning order, spawning into a world, 50000 entities.
