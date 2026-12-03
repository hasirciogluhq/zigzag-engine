# Animation (`animation.dll`, `Animation001`)

The engine holds the **data and the math**. Which clip plays, and when, is the user's decision: the caller calls `play` or sets the parameters its own graph reads.

- Data types: `src/engine/core/anim/skinned_model.hpp` (in `core`, so loaders and the renderer use them without loading the module).
- Interface: `src/engine/interface/i_animation.hpp` (`IAnimation`, `IAnimator`, `IFramePlayer`).
- Implementation: `src/engine/animation/` (`pose.cpp`: pure math and IK, `animator.cpp`: animators, `module.cpp`: the interface and 2D frame players).

## Data (`core`)

`anim::SkinnedModel_t`:

- `vertices`: `SkinnedVertex_t` (position, normal, uv, 4 joint indices, 4 weights summing to 1; 52 bytes, the same layout the renderer's `kPosNormalUvSkin` expects).
- `nodes`: the scene tree, stored **parent-first** (`Node_t`: name, parent, local translation / rotation / scale in the bind pose).
- `joints`: `Joint_t` = node index + inverse bind matrix.
- `clips`: `Clip_t` = name, duration, channels of keyframes per node, and `events` (`ClipEvent_t`: a name at a time in `[0, duration)`).
- `baseColor`: decoded RGBA8 texture, empty if the model has none.

`anim::Pose_t` is one `LocalTransform_t` (translation, rotation, scale) per node, in the order of `nodes`. `anim::ClipSample_t{clip, seconds}` names one clip at one moment; `clip < 0` is the bind pose.

2D: `anim::FrameClip_t` = name, `frames` (`Frame_t`: image index into the caller's atlas, duration in seconds, optional event name) and a mode (`EFrameLoop::kLoop`, `kPingPong`, `kOnce`).

## Pure calls (safe from any job)

| Call | Does |
| --- | --- |
| `findClip(model, name)` | clip index, or -1 |
| `bindPose(model, out)` | the bind pose |
| `sample(model, {clip, seconds}, out)` | the clip at that time, wrapped by its duration; an invalid clip is the bind pose |
| `blend(a, b, weight, out)` | per node mix at local TRS level (0 = a, 1 = b) |
| `mask(a, b, weight, boneMask, out)` | `blend` with each node's weight multiplied by `boneMask[node]` |
| `boneMask(model, node)` | 1 for the node and everything under it, 0 elsewhere |
| `additive(base, pose, reference, weight, out)` | `base + weight * (pose - reference)` (translation added, rotation and scale applied on top) |
| `skinMatrices(model, pose, out)` | resolves the hierarchy, one skin matrix per joint (node world × inverse bind), model space |
| `evaluate(model, from, to, blend, skin)` | `sample` both, `blend`, `skinMatrices`: the one-call form |

Pass skin matrices to the renderer as `DrawItem_t::bones`.

A common pattern for simple cases (and for a server): store only *which clip started when* and call `evaluate` with the current time each frame. Nothing about the pose needs to be saved or sent over a network.

## Animators

`createAnimator(&model)` → `IAnimator*` (one per character; the model must outlive it), `destroyAnimator`. Each `update(seconds)` runs, in order:

1. **Graph transitions** on every layer that has a graph.
2. **Time and fades**: every playing motion advances; root motion and events are collected.
3. **Layers**: the bind pose, then each layer blended over the result with its weight and bone mask (layer 0 is full body, weight 1, and always exists; `addLayer(weight, boneMask)` adds more).
4. **Root motion** removed from the pose.
5. **IK**: two-bone chains, then look-at.

`pose()` and `skin(out)` read the result.

- **play** `(layer, clip, {fadeSeconds, speed, loop})`: crossfades linearly from whatever the layer played (fades in progress are frozen at their current weights and fade out together). `play` removes the layer's graph.
- **Graph** `setGraph(layer, Graph_t)`: plain data. `states` play one clip or a **1D blend tree** (`blendPoints` sorted by threshold, `blendParameter`; the clips run in step at one normalized time). `transitions` go `from` a state (or `-1`: any other state) `to` a state when all `conditions` hold (`kGreater` / `kLess` a float, `kTrue` / `kFalse` a bool, `kTrigger`, `kFinished`: a non-looping state ended), with their own `fadeSeconds`. The first transition that holds fires, at most one per layer per update. Parameters: `setFloat`, `setBool`, `trigger` (stays set until a transition uses it), shared by all layers. `currentState(layer)` tells where a layer is.
- **Root motion** `setRootMotionNode(node)`: that node's translation is taken out of the pose (set back to its bind translation) and its movement during the last update is returned by `rootMotion()`, so the game (or the server) moves the character. Layer 0 only; loops are accounted for, so the per-update values sum to the clip's displacement.
- **Events**: each clip event crossed during an update is reported once (`nextEvent(out)` until it returns false). Only the newest motion of a layer reports, from its heaviest clip. Events not read before the next `update` are dropped.
- **IK** in model space, after the layers: `setTwoBoneIk({tip, target, weight})` bends `parent(parent(tip))` → `parent(tip)` → `tip` so the tip reaches the target (law of cosines at the middle joint, then the chain turned toward the target); an unreachable target leaves the chain straight, pointing at it. The bend stays in the chain's current plane (no pole vector yet). `setLookAt({node, target, forward, weight})` turns `node` so its local `forward` axis points at the target. Scale is ignored when placing joints.
- `updateAll(animators, seconds)` updates many animators in parallel with `threading::forEach` and returns when all are done. One animator is used by one thread at a time.

## 2D frame animation

`createFramePlayer()` → `IFramePlayer*`, `destroyFramePlayer`. `play(&frameClip, speed)` starts at frame 0; `update(seconds)` steps through frames by their durations (`kLoop` wraps, `kPingPong` turns at both ends, `kOnce` stops on the last frame and sets `finished()`). `frameIndex()` is the position in `frames`, `image()` the atlas index to draw. A frame's event is reported (`nextEvent`) each time the frame is entered, the first frame's at the first update.

## Not done yet

2D blend trees, additive layers inside an animator (use the pure `additive` call), root rotation, backwards playback, IK pole vectors.

## Loading (`assets.dll`, `Assets001`)

`IAssets::loadSkinned(path)` loads a model through Assimp and caches by path (`loadMesh` does the same for static meshes). The bytes come from `files.dll`, so a model inside a pack loads like one in a folder.

- **One file per model: use `.glb`.** Assimp is handed the file's bytes, so it cannot open companion files: a `.gltf` with a separate `.bin`, or an `.obj` with its `.mtl`, loses them. External textures named by a model are read through `files.dll`, relative to the model.
- **Single file:** mesh, skeleton and clips from one file.
- **Folder:** `character.glb` is the mesh + skeleton + base colour texture; every other `.glb` in the folder adds one clip named after its file stem (`idle.glb` → `"idle"`). Bone names must match. The folder is listed through `IFiles::list`, so this needs `files.dll` bound.
- At most `kMaxBones` (128) joints; larger models are rejected.
- Clip events are not read from files yet (`Clip_t::events` stays empty for loaded models).

The test fixture `assets/models/robot.glb` has 11 joints and the clips `idle` (2.0 s) and `wave` (1.6 s); it faces -Z, feet at y=0, units in metres.

## Tests

`src/tests/e2e/animation_test.cpp` (module `animation`): the old pose-math cases with the same numbers, the pure calls, crossfades, masked layers, graph transitions, blend trees, root motion, events, IK, `updateAll`, and the 2D frame player. `src/tests/e2e/assets_test.cpp` poses the loaded robot through `IAnimation`.
