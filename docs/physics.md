# Physics (`physics.dll`, `PhysicsFactory001`)

Interface: `src/engine/interface/i_physics.hpp` (`IPhysics`, created by `IPhysicsFactory::createWorld`). Implementation: `src/engine/physics/` on Jolt Physics.

Each `createWorld()` is a separate world. A server and a client-side prediction can each have their own in one process.

## Static world

`addStaticBox(center, halfExtents)` adds a box that never moves (ground, walls, props).

## Characters

A character is a capsule (`CharacterVirtual`): radius `kCharacterRadius` (0.3), height `kCharacterHeight` (1.8), **origin at the feet**.

- `createCharacter(feetPosition)` → handle (0 is invalid); `destroyCharacter(handle)`.
- `moveCharacter(handle, velocity, dt)` moves by `velocity * dt`, colliding with the world and sliding along it, and returns `CharacterResult_t{position, onGround}`. **Gravity is the caller's**: put it in the velocity.
- `setCharacterPosition(handle, feetPosition)` teleports and resets the velocity.
- `setCharacterCollisions(enabled)`: when on, characters cannot pass through each other. Default off.

## Ray tests

`raycast(origin, direction, maxDistance)` → `RayHit_t{hit, distance, point}`. It sees the **static world only**; characters are invisible to it.

For character hits use the capsule math in `engine/core/ray.hpp`: `rayCapsule(origin, direction, maxDistance, feet, radius, height)` and `raySphere`, with the same capsule constants. A hit test against "world and characters" is a `raycast` plus a `rayCapsule` per character, nearest wins.

## Jolt note

`RegisterDefaultAllocator()` must run before any Jolt object is constructed. That is why `CPhysicsSystem::Impl_t` is created inside `initialize()` and not in the constructor.
