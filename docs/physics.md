# Physics (`physics.dll`, `PhysicsFactory001`)

Interface: `src/engine/interface/i_physics.hpp` (`IPhysics`, created by `IPhysicsFactory`). Implementation: `src/engine/physics/` on Jolt Physics: `physics_system.cpp` (world, bodies, queries, events), `physics_characters.cpp`, `physics_state.cpp` (rollback).

`createWorld({.vars, .maxBodies, .maxBodyPairs, .maxContacts})` returns a ready world, or nullptr when a limit is 0 or too large. `destroyWorld(world)` frees it early; otherwise it lives until the module is unloaded. Worlds are independent: a server and a client prediction each have their own in one process. Create and destroy worlds on one thread; a world is used by one thread at a time and starts none.

## Rules for every call

- Calls work on arrays: the game keeps its own and hands in spans. When two spans differ in length, only the shorter length is processed.
- The order of a span is the order of simulation.
- Handles carry a generation. 0 is invalid; a stale handle is skipped and its output is a default value. Two worlds that create and destroy the same things in the same order give out the same handles.
- Numbers that are not finite are refused.
- `createBody`, `createCharacter`, `moveCharacter` and `raycast` are the same calls for one element.

## Bodies

`BodyDesc_t`: static, kinematic or dynamic; box, sphere or capsule, centred on the position, or a height field. Density is in kg/m³ (default 1000).

**Height fields** (`EBodyShape::kHeightField`, `BodyDesc_t::heightField`) are terrain: `samplesX` by `samplesZ` heights (2 to 4096 each, they may differ), `spacing` metres apart, copied on creation. Static bodies only, never a sensor.

- Sample (x, z) is `heights[z * samplesX + x]`, at `(x * spacing, height, z * spacing)` from the body's position, turned by its rotation. So sample (0, 0) is at the position, a row runs along +x and the rows follow each other along +z.
- A cell is two triangles that meet on the line from sample (x, z) to (x + 1, z + 1). Split a drawn mesh the same way and it matches.
- A sample of `kHeightFieldHole` is a hole: the triangles that use it do not collide.
- It is a surface without thickness. Overlaps find it only when the volume touches the surface, rays hit it from both sides (the normal is always that of the upper side), and a fast body should be a `bullet`.
- Heights are stored in 16 bits: the error is about 1/65000 of the range between the lowest and the highest sample.

- `readStates` / `writeStates` copy `BodyState_t` (position, rotation, velocities, awake). `writeStates` teleports, and is how a kinematic body gets its velocity. It does not wake what rested on the body; `destroyBodies` does.
- `applyImpulses` changes velocities at once, `applyForces` acts over the next `step`. Both act at the centre; a push at a point `p` adds the angular part `cross(p - position, push)`.
- `step(dt)` advances the bodies. Characters move only in `moveCharacters`.

**Layers:** two things collide when `(a.layer & b.mask) != 0 && (b.layer & a.mask) != 0`, 32 bits each. The same rule holds for bodies, sensors, characters against bodies and characters against each other. A query has only a mask: it finds bodies whose layer is in it.

## Characters

An upright capsule with its **origin at the feet** and its own radius, height and `maxSlope`.

- `moveCharacters(moves, dt, results)` moves each one by `velocity * dt`, sliding along what blocks it and pushing dynamic bodies. **Gravity is the caller's**: put it in the velocity. The result has the position, the velocity without the parts into what it touched, and the ground (normal and body).
- `CharacterDesc_t::maxStep` (default 0: off) lets a character on the ground walk up steps of that height. The round bottom rolls over `radius * (1 - cos(maxSlope))` more by itself (0.1 m with the defaults), also when `maxStep` is 0. It does not pull the character down a step: that is a fall, with the caller's gravity. A `CharacterState_t` taken on the very edge of a step does not say that the character stood there, so a client that replays from it may be a few ticks behind until the next state.
- `resizeCharacters` is crouch and stand up: the feet stay, and a larger capsule is refused where it would be inside something.
- `writeCharacters` teleports.
- `setCharacterCollisions(true)` makes characters block each other. Default off.

Bodies do not see characters: a box flying into a standing character is stopped only when the character moves.

## Queries

`castRays` gives the closest hit of each ray (distance in metres, point, normal, body). `overlapSphere` and `overlapBox` give the bodies touching a volume, sorted by handle. Queries never return sensors or characters.

For character hits use `rayCapsule` / `raySphere` in `engine/core/ray.hpp` with the character's radius and height. A hit test against "world and characters" is a `raycast` plus a `rayCapsule` per character, nearest wins.

## Events

`takeEvents` moves out what every `step` since the last call collected: contact begin / end between bodies, sensor begin / end. The order is stable (by step, then by handles).

- Bodies that fall asleep while touching still touch: no end event.
- Destroying a body ends its contacts; the handle in that event is stale.
- A sensor reports dynamic and kinematic bodies, and characters (`SensorEvent_t::character`). Characters are tested where they stand at the end of `step`, so a client that only moves characters gets no sensor events.

## Rollback

`saveState` writes the whole dynamic state: bodies, contacts, gravity, characters and their sizes. `restoreState` puts it back; the same calls after it give the same bits, on the same machine and build. There is no promise across platforms or builds.

It returns false and changes nothing when the bytes are damaged or the world does not have exactly the bodies and characters of the save. The bytes are for the memory of the same process: a checksum finds damage, not an attacker, so never restore bytes from the network.

Events not taken yet are dropped by a restore, because the steps that follow produce them again. `setCharacterCollisions` and the variables are settings, not state.

## Offline, server, client

The calls are the same everywhere; only who decides differs.

- **Offline:** every tick `moveCharacters`, `step`, `takeEvents`.
- **Server:** every tick `moveCharacters` with the players' inputs, `step`, then send `awakeStates` and the `CharacterState_t` of the characters. `awakeStates` holds every awake body, and once, with `awake = false`, each body that fell asleep in that step. Repeat that last state until it is acknowledged when the transport may lose it.
- **Client:** build the same map in the same order (or map the server's handles to its own), `writeStates` with the bodies received, `writeCharacters` with its own character as the server last confirmed it, then `moveCharacters` again for every input the server has not seen yet. Moving a character pushes dynamic bodies on the client too; the next snapshot corrects them.

## Variables

Defined on `PhysicsWorldDesc_t::vars` when given, read at every `step`, all replicated:

| Variable | Default | Meaning |
| --- | --- | --- |
| `phys_gravity_x`, `_y`, `_z` | 0, -9.81, 0 | m/s² |
| `phys_substeps` | 1 (1..16) | collision steps per `step` |
| `phys_sleep` | on | bodies at rest sleep |

## Jolt notes

- `RegisterDefaultAllocator()` must run before any Jolt object is constructed. `CJoltUse` does the process-wide setup, counted over all worlds, and is the first member of `CPhysicsSystem`.
- Jolt's object layers have 16 bits. Each distinct (layer, mask, moving, sensor) combination gets one, so a world can hold 65535 combinations; they are never given back.
- Jolt's height field is square. A grid that is not is padded with holes up to its longer side, so a long narrow grid costs the memory of the square: split it into several bodies.
- Jolt's contact listener only records. The records are sorted and turned into events after the step.
