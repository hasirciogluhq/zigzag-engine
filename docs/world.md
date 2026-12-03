# World (`world.dll`, `WorldFactory001`)

Entities and what links them: handles, a transform hierarchy, names / tags / user data, and pawn / controller. What an entity *is* (health, input, AI, a mesh) stays the game's: the engine keeps no game components. Interface: `src/engine/interface/i_world.hpp`. Implementation: `src/engine/world/module.cpp` (EnTT, which never appears in the interface).

## How a host gets one

```cpp
auto* factory = worldModule.getInterface<zigzag::IWorldFactory>(zigzag::kWorldFactoryInterface);
zigzag::IWorld* world = factory->createWorld();   // a client and a server each create their own
// ...
factory->destroyWorld(world);                     // or leave it: the rest go when the module exits
```

A world is not thread-safe: call it from one thread.

## Handles

`EntityId_t` is a plain 32-bit handle (index + generation). `kInvalidEntity` (0) is never valid. After `destroy`, the old handle stays refused even when its index is reused, so a stale handle can never reach a new entity. Every call on a dead handle does nothing; getters return the default. Handles belong to one world.

A game with its own ECS keeps it and stores its key in the entity's `userData` (a `uint64`).

## What it gives

| Need | Use |
| --- | --- |
| Entities | `create`, `destroy(entity, EDestroyChildren)`, `alive`, `count` |
| Data the engine never reads | `setName` / `name`, `setTags` / `tags` (a 64-bit mask), `setUserData` / `userData`, `setEnabled` / `enabled` |
| Hierarchy | `setParent(child, parent, EReparent)`, `parent`, `children` (in attach order) |
| Transforms | `setLocal(Transform_t{translation, rotation, scale})`, `local`, `world` (a `glm::mat4`) |
| Queries | `byTag(mask)` (any of the bits), `byName(name)`, `all()`: arrays of handles, no particular order |
| Events | `nextEvent()` until it returns nothing, every frame |

- **World matrices are cached.** `world()` recomputes only entities whose local transform or parent changed, and their subtrees.
- **Reparenting:** `EReparent::kKeepWorld` keeps the entity where it is (its local transform is recomputed); `kKeepLocal` keeps the local transform, so it moves with the new parent. `kInvalidEntity` as parent makes a root. A parent inside the child's own subtree is refused.
- **Destroying a parent:** `EDestroyChildren::kDestroy` destroys the subtree; `kRelease` makes the children roots that keep their world position.
- **2D** is the same hierarchy: put the layer (or 0) in `translation.z`, rotate around Z (`glm::angleAxis(angle, {0, 0, 1})`), keep `scale.z = 1`.

## Pawn / controller

A control model with no game rules and no input:

- **Pawn** (`makePawn(entity)`): what is controlled (a character, a vehicle, a camera).
- **Controller** (`createController(protectsPawn)`, a new entity): what controls it (a player, a bot). It drives at most one pawn.
- `possess(controller, pawn)`: the controller drops its old pawn and its view target, then drives the pawn. `pawnOf`, `controllerOf` read the link.
- **Take over:** `possess` on a pawn another controller drives. That controller is remembered as *displaced*; on `unpossess` the pawn goes back to it if it has no pawn by then (a player releases a bot's body, the bot keeps walking).
- `protectsPawn`: no other controller can take over this controller's pawn (`possess` returns false).
- **Spectate:** `setViewTarget(controller, pawn)` watches a pawn without driving it; `viewTarget` is the watched pawn while it lives, otherwise the controller's own pawn; `clearViewTarget`.
- `destroy` clears the links first: a destroyed controller releases its pawn (which returns to its displaced controller); a destroyed pawn is taken from its controller.

## Events

`WorldEvent_t{type, entity, other}`, oldest first:

| Event | `entity` | `other` |
| --- | --- | --- |
| `kCreated` | the new entity | |
| `kDestroyed` | the destroyed entity (already stale) | |
| `kParentChanged` | the child | the new parent, or `kInvalidEntity` |
| `kPossessed` | the pawn | the controller now driving it |
| `kReleased` | the pawn | the controller that stopped driving it |

A take over gives `kReleased` (old controller) then `kPossessed` (new one). Events are kept until read.

## Tests

`src/tests/e2e/world_test.cpp`: the control rules, stale handles, the hierarchy (world matrices, reparenting, destroy / release), data and queries, event order, two independent worlds.
