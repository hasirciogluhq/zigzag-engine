# Visibility (`visibility.dll`, `VisibilityFactory001`)

What can be seen: a world of bounding boxes, culled for any number of views in one call, plus plain spatial queries. Pure CPU on the shared thread pool: no GPU, no window, so a dedicated server can load it for network relevance (who is relevant to whom) as well as a renderer for culling. Interface: `src/engine/interface/i_visibility.hpp`. Implementation: `src/engine/visibility/`.

`render.dll` culls with it: one `cull` per frame for every camera and shadow view, looked up by `DrawItem_t::visibility`, and each view draws the LOD picked here (`DrawItem_t::lods`, [rendering.md](rendering.md)).

## How to use it

```cpp
auto* factory = module.getInterface<zigzag::IVisibilityFactory>(zigzag::kVisibilityFactoryInterface);
zigzag::IVisibilityWorld* world = factory->createWorld();          // one per scene / server map

zigzag::VisibilityObject_t desc;
desc.flags = zigzag::kVisibilityDynamic;                          // or kVisibilityStatic (default), | kVisibilityOccluder
desc.layerMask = 0b01;
desc.lodDistances = {20.0f, 80.0f};                               // LOD 1 from 20 m, LOD 2 from 80 m
desc.userData = entityId;                                         // handed back with each visible item
zigzag::VisibilityHandle_t handle = world->add(bounds, desc);
world->move(handle, newBounds);                                   // false: stale handle
world->remove(handle);

std::vector<std::vector<zigzag::VisibleItem_t>> visible;          // one array per view, reused between frames
world->cull(views, visible);                                      // views: camera, shadow views, 2D cameras ...
```

Every call takes and returns arrays: never one call per object per frame. A world is not thread-safe; call it from one thread. `destroyWorld` frees a world early, otherwise the factory keeps it until the module is unloaded.

## What it gives

| Need | Use |
| --- | --- |
| Objects | `add(bounds, {flags, layerMask, lodDistances, userData})` → handle (slot index + generation; 0 = invalid bounds), `move`, `remove`, `contains`, `count`. A removed object's handle is refused forever. |
| Culling | `cull(views, results)`: per view the visible items (`handle`, `lod`, `userData`), sorted by handle |
| Who is near / inside | `inSphere(center, radius, mask, out)`, `inBox(box, mask, out)`, `inFrustum(viewProjection, mask, out)` → handles, sorted |
| Numbers | `stats()`: objects (static / dynamic), and for the last cull: tested, visible, occluded, time in ms |

A `VisibilityView_t` is the view-projection matrix (depth 0..1, as everywhere in the engine: `glm::perspectiveRH_ZO` / `orthoRH_ZO`), the eye position, a far distance (0 = none), a layer mask, a LOD bias and an occlusion switch. For each view an object is kept when:

1. its layer mask and the view's share a bit,
2. the nearest point of its box is no farther from the eye than `farDistance`,
3. its box is not entirely outside one frustum plane (a box near a frustum corner may be kept: conservative),
4. with `occlusion` on, no occluder hides it (below).

The LOD index is the number of `lodDistances` entries (ascending, 0 ends the list) that `distance * lodBias` has reached, the distance being from the eye to the nearest point of the box. It is only a number: the user maps it to a mesh (the 3D renderer: 0 is `DrawItem_t::mesh`, 1, 2, ... are the entries of `DrawItem_t::lods`, a LOD beyond the list draws the last one).

2D uses the same world with flat boxes (`min.z == max.z`) and an orthographic view.

## How it works

- **Static** objects sit in a BVH (median split, leaves of 4) that is rebuilt before the next cull / query after any static add, move or remove. Moving a static object is allowed but costs a rebuild: flag movers `kVisibilityDynamic`.
- **Dynamic** objects sit in a loose grid (32 m cells, keyed by the cell of the box centre); each cell keeps the union of its members' boxes, so a large object is never missed.
- BVH nodes and grid cells carry the union of their members' boxes and layer masks; whole subtrees / cells are skipped by the same tests as single objects.
- Views run in parallel with `threading::forEach` ([threads.md](threads.md)); each view only reads the world and writes its own array. Results are sorted by handle, so they are the same with 1 worker or many.

## Software occlusion

Per view with `occlusion = true`: a 128 x 64 CPU depth buffer, filled from the boxes flagged `kVisibilityOccluder` that passed the view's other tests, then every other candidate is tested against it. It is **conservative**: it may keep a hidden object, it never drops a visible one.

- An occluder marks only pixels whose whole square lies inside its silhouette (the convex hull of its projected corners), and writes the depth of its farthest corner.
- An object is dropped only when every pixel its screen rectangle touches holds a depth nearer than its nearest corner.
- A box with a corner behind the eye is never hidden and never hides; an occluder reaching very far off-screen is skipped.

Flag only boxes that are really solid (walls, building blocks, terrain chunks seen from the side): the module trusts that the whole box is opaque. It does not rasterize meshes, so thin or concave occluders give little; the buffer is small, so distant small occluders give little too.
