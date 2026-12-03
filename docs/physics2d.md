# 2D physics (`physics2d.dll`, `Physics2DFactory001`)

Interface: `src/engine/interface/i_physics2d.hpp` (`IPhysics2D`, created by `IPhysics2DFactory::createWorld(desc)`). Implementation: `src/engine/physics2d/module.cpp` on Box2D v3.1 (xmake package `box2d`). No GPU, no window: it runs on a dedicated server and in tests without a display.

Each `createWorld({vars})` is a separate world; `destroyWorld` frees one early, otherwise the factory keeps it until the module is unloaded. A world is not thread-safe: call it from one thread. Box2D gets no task system, so it runs on the calling thread and starts no thread of its own.

**Units:** metres, seconds, kilograms; +y is up; angles in radians, counter-clockwise. Only `glm::vec2` and plain integers cross the interface; no Box2D type does.

## Handles

Bodies, shapes, chains, joints and characters are `uint64_t` handles. `0` is invalid. A handle carries a generation, so after its object is destroyed it is refused forever (getters return zero values, setters return `false`), and a handle of another world is refused too. Bodies, shapes, chains and joints are Box2D ids packed into the integer (index, world, 16-bit generation); characters live in the module's own slots.

## Variables

Defined on the `IVars` given in `Physics2DWorldDesc_t` (none given: the defaults). They are read at every `step()`. Worlds sharing one `IVars` share them.

| Variable | Default | |
|---|---|---|
| `phys2d_gravity_x`, `phys2d_gravity_y` | 0, -10 | m/s², replicated |
| `phys2d_substeps` | 4 (1..16) | solver substeps per `step()`, replicated |
| `phys2d_hit_speed` | 1 | slowest approach (m/s) that gives a hit event |
| `phys2d_restitution_speed` | 1 | slower impacts do not bounce |
| `phys2d_sleep` | on | bodies at rest sleep |
| `phys2d_continuous` | on | continuous collision of dynamic bodies against static ones |

## Stepping

`step(dt)` advances by `dt` with `phys2d_substeps` substeps. The host owns the fixed-step loop (an accumulator calling `step(1/60)`); the same inputs and the same steps give bit-identical results.

## Bodies

`createBody(Body2DDesc_t)`: static / kinematic / dynamic, position, angle, velocities, linear and angular damping, gravity scale, fixed rotation, bullet (continuous collision against dynamic bodies too), enabled, allow sleep, and a `uint64` user data slot (an entity id) that `bodyUserData()` hands back. Getters: `position`, `angle`, `worldCenter`, `linearVelocity`, `angularVelocity`, `mass`, `isAwake`. Setters for each property, `setTransform` (teleport; wakes the body so its contacts are rebuilt and their end reported), forces, impulses and torques. `destroyBody` also removes its shapes, chains and joints.

## Shapes

`addBox`, `addCircle`, `addCapsule`, `addPolygon` (convex hull of 3..8 points, optional rounding radius), `addSegment` (two-sided line), in body space, each with a `Shape2DDesc_t`:

- `density`, `friction`, `restitution` (the larger of two shapes' values is used).
- `sensor`: reports overlaps as sensor events, never pushes, and is never returned by queries.
- `layer` / `mask` (32 bits each): two shapes collide when `(a.layer & b.mask) && (b.layer & a.mask)`.
- `oneWay`: only collides with things above it. Bodies and character movers pass up through it from below and land on top. For bodies this is Box2D's pre-solve: a contact is kept only when its normal points up from the platform and the body is not moving up relative to it. A body rising through is either below it (normal down) or still moving up; a body whose jump peaks while it is mostly through is lifted onto the top.

Bad geometry (zero size, collinear polygon, fewer than 4 chain points) gives handle 0.

**Chains** (`addChain`): one-sided edge chains for static ground. Solid is on the left of the direction of travel (counter-clockwise around solid). A loop is closed; an open chain does not collide on its first and last segment (they only smooth the joint with a neighbour). Chain segments are removed with `removeChain`, not `removeShape`.

## Tilemap colliders

`addTileColliders(TileGrid2D_t)` takes plain grid data (`width`, `height`, `tileSize`, `origin` = lower-left corner of cell (0, 0), `solid[y * width + x]`, row 0 at the bottom) and makes one static body. It traces the outline of every solid region and every hole, keeps only the corners, and makes each outline a closed chain. Neighbouring tiles therefore share no inner edges and straight runs are one segment: a box sliding across tile borders never catches. Two regions touching only at a corner stay separate outlines. It depends on no tilemap type: a 2D renderer's or the game's tilemap hands in the flags (Tiled stores rows top-down: flip them).

A body spawned inside solid tiles is not pushed out (chains are one-sided).

## Joints

`createJoint(Joint2DDesc_t)` with anchors and axis in world space at creation:

| Type | Keeps | Uses |
|---|---|---|
| `kRevolute` | bodies pinned at `anchorA` | angle limit, motor (torque), spring to the start angle |
| `kPrismatic` | B slides along `axis` only, no rotation | translation limit, motor (force), spring |
| `kDistance` | `anchorA` on A and `anchorB` on B at `length` (< 0: as created) | length range, spring, motor |
| `kWeld` | the relative pose | spring = soft weld; off = rigid |
| `kWheel` | B moves along `axis`, rotates freely | suspension spring, limit, motor (torque) |
| `kMouse` | drags `bodyB` toward a target | `hertz`, `dampingRatio`, `maxForce`; move it with `setMouseTarget` |

The mouse joint uses a static ground body the world makes on first use. `setMotorSpeed` works on revolute, prismatic, wheel and distance joints.

## Character mover

`createCharacter(Character2DDesc_t)` makes a vertical capsule (`radius`, `height`) whose **position is the feet**. It owns a kinematic body (`characterBody`): sensors see it and it pushes dynamic bodies when the world steps. Destroy it with `destroyCharacter` (`destroyBody` refuses that body).

`moveCharacter(handle, velocity, dt)` is Box2D's mover loop: gather the planes touching the capsule (`b2World_CollideMover`), solve the furthest allowed move (`b2SolvePlanes`), sweep there, repeat up to five times. Then:

- **Gravity is the caller's**: put it in the velocity (as in `physics.dll`). The returned `velocity` has the parts into walls, ground and ceiling removed; keep it for the next frame.
- **Slopes** up to `maxSlope` (default 45°) are climbed; steeper ground acts as a vertical wall, so the mover does not climb it.
- **Ground check** without stepping: the most upward-facing surface within `groundProbe` (5 cm) under the feet; `onGround` when it is not too steep and the mover is not moving up. `groundNormal` and `groundBody` tell what it stands on.
- **One-way** shapes block it only from above while it is not moving up: it jumps up through them and lands on them.
- Sensors never block it. Dynamic bodies and other characters do.
- `hitWall` / `hitCeiling` say what stopped it this move.

`setCharacterPosition` teleports. What the game does with `onGround` (jumping, coyote time, friction) is the game's.

## Queries

All take a layer `mask` (shapes whose layer is in it are seen, whatever their own mask) and never return sensors.

- `rayCast(origin, translation, mask)` → closest `Ray2DHit_t{hit, shape, body, point, normal, fraction}`; `rayCastAll` → every hit, nearest first.
- `shapeCast(points, radius, translation, mask)`: sweeps a convex shape given as 1..8 world points plus a radius (one point = circle, two = capsule, four = box). Starting inside something gives fraction 0 and a zero normal.
- `overlapPoint`, `overlapBox(center, halfExtents, angle)`, `overlapCircle` → touching shapes as `{shape, body}`, sorted by shape handle.

## Contact events

The world collects events over every `step()`; `takeEvents(out)` moves them out (the game polls, nothing calls back):

- `contactBegins` (shapes, bodies, point, normal from A to B) and `contactEnds` (body 0 when the shape was already destroyed).
- `hits`: two shapes met faster than `phys2d_hit_speed`; point, normal, `approachSpeed` and `impulse` (the total normal impulse of that step; 0 if they already separated).
- `sensorBegins` / `sensorEnds`: sensor shape, visitor shape and their bodies.

The engine does not decide what a contact means (damage, sounds, pickups): that is the game's.

## Debug draw and stats

`debugDraw(options, out)` turns Box2D's debug drawing into `DebugLine2D_t{a, b, color 0xRRGGBB}` (circles as 16 segments) for the host to hand to a 2D renderer. Options: shapes, joints, bounds, contacts, mass.

`stats()`: bodies, awake bodies, shapes (a chain counts each segment), contacts, joints, characters, steps, last step time.

## Tests

`src/tests/e2e/physics2d_test.cpp` (no display): falling and resting, restitution, layers, sensors, ray / shape casts, overlaps, each joint type, the mover (slope, wall, too-steep slope, one-way platform), one-way platforms for bodies, tile colliders (seams, holes, corner-touching cells), contact events once, stale handles, two worlds, determinism, variables, debug draw, stats.
