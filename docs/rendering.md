# Rendering (`render.dll`, `Renderer001`)

Interface: `src/engine/interface/i_renderer.hpp` (`IRenderer`); types: `interface/render_types.hpp`. The renderer is **the 3D frame only**: it owns meshes, views, the pass order, sorting, batching / instancing, skinning uploads, debug lines and world-space text. It owns **no look and no policy**:

| Question | Answered by | Page |
| --- | --- | --- |
| What does a surface look like? | `materials.dll` (`IMaterials::prepare`: pipeline, parameters, textures, sort key) | [materials.md](materials.md) |
| What light arrives, which shadows? | `lighting.dll` (`ILighting::prepare`: shadow views, atlas, bindings, fog) | [lighting.md](lighting.md) |
| What is skipped? | `visibility.dll` (`IVisibilityWorld::cull`) | [visibility.md](visibility.md) |
| How is the image finished? | `postfx.dll` (`IPostFx::render`) | [postfx.md](postfx.md) |
| Glyphs of world-space text | `text.dll` (`IText::layout`, atlas pages) | [text.md](text.md) |
| GPU calls | `graphics.dll` (`IGraphics`); `render.dll` never includes SDL | [graphics.md](graphics.md) |
| Bytecode of its own shaders | `shaders.dll` (`render_debug.hlsl`, `render_text.hlsl`, `render_scene_depth.hlsl`, `render_motion.hlsl`) | [shaders.md](shaders.md) |

Every call across these borders takes arrays (decision 11): one `cull` for all views, one `prepare` per material pass and variant per frame, never a virtual call per object.

**Conventions:** right-handed, +Y up, yaw 0 looks toward -Z, projection depth 0..1 (`perspectiveRH_ZO` / `orthoRH_ZO`), metres, seconds, radians. Colours handed to the renderer (clear colour, debug lines, text) are linear HDR.

## Host wiring (in this order)

```cpp
platform->createWindow({...});
graphics->initialize({.window = platform->nativeWindow()});
shaders->initialize({.compiler = compiler /* may be nullptr */, .vars = vars, .targets = {deviceTarget}});
lighting->initialize({.graphics = graphics, .shaders = shaders, .vars = vars});
materials->initialize({.graphics = graphics, .shaders = shaders, .vars = vars, .defines = lighting->shaderDefines()});
postfx->initialize({.graphics = graphics, .shaders = shaders, .vars = vars});
IVisibilityWorld* world = visibilityFactory->createWorld();
text->bindVars(vars);
renderer->initialize({.graphics = graphics, .shaders = shaders, .materials = materials, .lighting = lighting,
                      .visibility = world, .postfx = postfx, .text = text, .vars = vars});

const MeshData_t box = makeBoxMesh("box");
MeshHandle_t mesh = renderer->createMesh(makeMeshDesc<Vertex_t, uint32_t>("box", box.vertices, box.indices));
MaterialId_t red = materials->create(materials->findTemplate("lit"));
materials->setColor(red, "base_color", {1, 0, 0, 1});
VisibilityHandle_t seen = world->add(bounds, {.flags = kVisibilityDynamic});
PostStackId_t stack = postfx->createStack();
postfx->setEnabled(stack, kPostTonemap, true);
```

Every frame:

```cpp
threads->pumpMain(); files->pump(); shaders->pump(); materials->pump(); postfx->pump();
lighting->beginFrame(); lighting->submit(shortLivedLights);   // the game's lights (handles persist)
renderer->beginFrame({.timeSeconds = t, .deltaSeconds = dt});
renderer->setView({.view = camera.view(), .projection = camera.projection(), .postStack = stack});
renderer->submit(items);                                       // std::span<const DrawItem_t>, or one item
renderer->submitText({.family = font, .utf8 = "Door", .transform = model, .billboard = true});
renderer->submitDebugLine(from, to, {0, 1, 0, 1});
renderer->endFrame();
```

Shutdown in reverse: renderer first, then the modules it was given. The renderer never calls `lighting->beginFrame()` (that would drop the game's lights) and never pumps another module.

## What it receives

`RendererDesc_t`: `graphics`, `shaders`, `materials` are required. `lighting` may be null (no shadows, no light bindings: draw only materials that do not include `lighting.hlsli`). `visibility` null: nothing is culled. `postfx` null: the HDR image is blitted into the output unfinished. `text` null: `submitText` does nothing. `vars`: the variables below.

| Variable | Default | Meaning |
| --- | --- | --- |
| `render_scale` | 1 (0.25..2) | HDR target size per view pixel; postfx scales to the view |
| `render_instancing` | on | equal (material, mesh) runs become one instanced draw |

## Views

`setView` **adds** a view (at most `kMaxViews` = 16 per frame); views are drawn in the order set. Each view has camera matrices (near / far are read from the projection), a **target** (invalid: this frame's swapchain image; a texture: render-to-texture, a colour target of the host's), a **rectangle** of the target (`x, y, width, height`; 0 = whole target: split screen, picture in picture), a postfx **stack**, a **layer mask** (a draw shows when `(layerMask >> item.layer) & 1`), a clear colour and `encodeSrgb` for texture targets.

Every view draws into its own pooled HDR (`RGBA16F`) + depth target of `rectangle * render_scale`; views of one size share them (they are recorded one after another). `postfx` resolves the HDR image into the view's output: straight into the target when the view covers all of it, otherwise into a pooled image of the target's format that is then copied into the rectangle (`PostRenderDesc_t` has no output rectangle). Pool entries unused for 3 frames are freed.

### The history of a view

Effects that use the last frame (eye adaptation, temporal antialiasing) need to know which view of the last frame was the same camera. Give each camera a number of its own, the same every frame, and say when it jumps:

```cpp
renderer->setView({.view = camera.view(), .projection = camera.projection(), .postStack = stack,
                   .historyId = 1,                       // the player's camera; the mirror has 2, the map 3
                   .cameraCut = respawned || newTarget});  // true for one frame
```

- The renderer then fills `PostRenderDesc_t` with the matrices and the jitter of the last frame, the time since then, `historyId` and `historyValid`, and postfx keeps images from frame to frame ([postfx.md](postfx.md), "Images kept from frame to frame").
- The history starts over (`historyValid` false for one frame) with `cameraCut`, when the view's rectangle or the size of its HDR target changes (`render_scale` too), and after more than 3 frames without the view (several `endFrame` calls with one `timeSeconds` are one frame).
- An id belongs to one view per frame. A second view with it is drawn without history, and `lastError()` says so.
- **Jitter:** when an enabled effect of the view's stack has `EPostNeed::kJitter`, each frame is drawn moved by less than half a pixel of the HDR target, in a pattern (Halton 2, 3) of the largest `jitterSamples` of these effects. The places of one pattern add up to 0. A picture smaller than the output (`render_scale` below 1) gets a longer pattern, so that each pixel of the output still sees `jitterSamples` places: 4 times as many at 0.5. Without such an effect, or without an id, the view is drawn with exactly the matrix that the game set.
- Everything drawn in the colour passes moves together: draws, world-space text, debug lines, the overlay queue, scene depth. The view block of the materials and `PostRenderDesc_t::projection` contain the jitter, so a position worked out from depth is right.
- Culling, LODs (`ILodPicker` too), lights and shadow cascades use the matrix without jitter: nothing pops or crawls with it. The game's matrix is never changed or handed back, so picking and labels that the game projects itself stay still.
- A material that builds its clip position with another matrix than `viewProjection` does not get the jitter.
- Cost without an effect that wants it: one `IPostFx::needs()` per view, on the CPU. No pass, no image.

## Draw items

`DrawItem_t`: `mesh`, `material` (`MaterialId_t` from `IMaterials`), `transform`, `bones` (skin matrices of a skinned mesh, copied, at most `kMaxBones` = 128; empty = bind pose), `lods` (the meshes of LOD 1, 2, ..., below), `visibility` (the object's handle in the visibility world; 0 = never culled, LOD 0 without a LOD picker), `layer` (0..31), `castShadow`, `fullscreen` (no mesh: a full-screen triangle, for materials like the built-in `sky`; never culled, never in shadow passes), `motionId` ("Motion pass" below). Stale meshes or materials are skipped quietly.

**LODs:** `mesh` is LOD 0, `lods` lists the coarser meshes (copied, at most `kVisibilityMaxLods - 1` = 7). The distances live in the visibility world (`VisibilityObject_t::lodDistances`), and `visibility.dll` picks the LOD per view, so two views of one frame may draw one object differently. Empty `lods`: always `mesh`. A LOD beyond the list draws its last entry; a stale entry, or one whose vertex layout differs from `mesh`, draws the nearest finer valid one. A shadow view draws the LOD of its camera view when that view shows the object, so the shadow matches the shape; for an object only the light sees, the shadow view's own LOD.

```cpp
const std::array lods{boxLod1, boxLod2};  // read inside submit()
VisibilityHandle_t seen = world->add(bounds, {.lodDistances = {20.0f, 80.0f}});
renderer->submit({.mesh = box, .material = red, .transform = model, .lods = lods, .visibility = seen});
```

**Another rule for the LOD** (size on the screen, a quality setting, a forced level): implement `ILodPicker` and hand it over with `setLodPicker`. `pick` is called once per camera view with an array of all draws that have `lods` and a layer the view shows (mesh, transform, number of LODs) and writes the LOD of each; `kLodByDistance`, the start value, keeps the distance rule for that draw. The answer also holds for the shadows of that view, for objects outside of the camera too, and for draws without a visibility handle. The picker belongs to the caller: `setLodPicker(nullptr)` before it goes away. Without a picker nothing changes.

**Meshes** are geometry, so they stay here: `createMesh(MeshDesc_t)` / `updateMesh` / `destroyMesh`. Layouts follow the material slot convention (`i_materials.hpp`): `kPosNormalUv` (loc 0 position, 1 normal, 2 uv; 32 bytes, `Vertex_t`) and `kPosNormalUvSkin` (+ 3 joints as `ubyte4`, 4 weights; 52 bytes, `anim::SkinnedVertex_t`). Instanced draws add buffer 1 per instance with the model matrix columns at locations 8..11.

**Dynamic meshes** (trails, ropes, cloth, generated ground): `maxVertices` and `maxIndices` in the description reserve room, `updateMesh` replaces the whole content, every frame if needed. Every layout and index type works, in the colour and the shadow pass.

```cpp
MeshDesc_t desc{.debugName = "trail", .maxVertices = 1024, .maxIndices = 4096};  // may start empty
MeshHandle_t trail = renderer->createMesh(desc);
renderer->updateMesh(trail, std::as_bytes(std::span{vertices}), std::as_bytes(std::span{indices}));
```

The sizes of the spans are the new counts; no indices draws nothing. Too much data, a static mesh or a stale handle is refused (`false`, `lastError()`) and the mesh keeps its content. The buffers are updated with `kDiscard`, so data the GPU still reads is never overwritten. Draws are recorded in `endFrame`, so all draws of a frame show the last update before it. The centre used to sort transparent draws follows the new vertices; the culling bounds are the game's, in the visibility world (`IVisibilityWorld::move`). Index values are not checked. Static meshes take the same path as before.

## The frame (`endFrame`)

1. **Frame:** with `graphics->currentFrame()` open (the host began it) the renderer draws into it and leaves it open; otherwise, when a view targets the swapchain, it begins and ends the graphics frame itself; with texture views only it `submit()`s.
2. **Lighting:** `lighting->prepare(view)` for every view (shadow views, atlas, fog). Lighting keeps one view's GPU data at a time, so views after the first are prepared again right before they are drawn.
3. **Visibility:** one `cull` for every camera view and every shadow view of the frame (shadow views use their eye and far distance from lighting, the camera's layer mask). Its results become one flat array of (item, mesh of the chosen LOD) with a range per view, which steps 4 and 5 read.
4. **Materials:** one `prepare` per material pass and variant for every material of the frame. Registered passes: colour (static, skinned, instanced, full-screen) into `RGBA16F` + the device's depth format; shadow (static, skinned, instanced) into lighting's atlas format with its depth bias. The instanced variant is asked only for materials that one view draws more than once with one mesh (the LOD's mesh). A material whose shader still compiles draws the fallback `prepare` returns: nothing ever waits.
5. **Sort and batch** per view and per shadow view: by queue, then by the materials' sort key, material, mesh, front to back; the transparent queue back to front. A run of equal (pipeline, material, mesh) (the mesh actually drawn, so LODs never mix) becomes one instanced draw when the material's instanced variant is ready (not for transparent or skinned draws).
6. **Upload** once, outside any pass: instance matrices, debug line vertices, text vertices and changed atlas rows.
7. **Per view:** shadow pass (one depth pass on `frame.shadowAtlas`, per shadow view viewport + scissor = its atlas rect, view block with the shadow view's matrix) → `lighting->upload()` → surface pass, when an effect wants it → colour pass (clear; view block pushed to vertex b0 and fragment b0; `bindLighting(lighting->bindings())` after every pipeline change) drawing the queues background, opaque, alpha-test, transparent, then world-space text, then debug lines, then the overlay queue → motion pass, when an effect wants it → `postfx->render` into the view's output.

**Scene depth:** when a view draws a material with `state.sceneDepth` ([materials.md](materials.md)), its colour pass is split: the queues before transparent, then a full-screen pass that writes the depth target as linear view depth into a pooled `R32F` texture, then a second colour pass over the same HDR and depth targets (loaded, not cleared) for the rest. The depth test of the transparent draws stays. The texture has the view's HDR size, so it is right for every view, rectangle, target and `render_scale`. That is two more passes and one more draw for this view; a view without such a material is recorded exactly as before.

**Surface pass:** when an enabled effect of the view's stack has `EPostNeed::kSurface` ([postfx.md](postfx.md)), the opaque and alpha-tested draws of the view are drawn once more before the colour pass, into a pooled `RGBA16F` image of the HDR size: world normal, roughness and reflectance ([materials.md](materials.md), "The surface shader"). It uses the same meshes, LODs, bones, instancing, matrix and jitter as the colour pass. It borrows the view's depth image, which the colour pass clears afterwards. Transparent draws, the sky, text and lines are not in it. The cost is about a second drawing of the opaque scene without its light: 2000 draws at 1920×1080 took about 0.75 to 0.85 ms against 0.95 to 1.15 ms for the colour pass (Apple GPU, upper bounds from `graphics_gpu_times`). Views without such an effect have no pass, no image and the same draws. `stats().surfaceDrawCalls` counts its draws; `batches` and `instances` do not.

**Motion pass:** when an enabled effect of the view's stack has `EPostNeed::kMotion` ([postfx.md](postfx.md)) and the view has a last frame ("The history of a view"), one more pass follows the colour pass, into a pooled `RG16F` image of the HDR size: for each pixel, uv now minus uv one frame ago, without the jitter. First a full-screen draw works it out from the depth and the matrices of the last frame. That is right for everything that stands still. Then the things that moved themselves are drawn over it, and only those. The game says which draw is the same thing as in the last frame:

```cpp
renderer->submit({.mesh = body, .material = paint, .transform = model, .motionId = (uint64_t{entity} << 8) | part});
```

- One number per draw, the same every frame: a car of four meshes has four. Two draws with one number are reported in `lastError()`, and the second one does not move.
- A thing that moves and has no number gets the motion of the ground behind it, and smears in temporal effects. That includes the weapon in the hand, which moves with the camera. Things that never move need no number.
- The renderer keeps the transform and the bones of each number for one frame. A number has no motion in its first frame, after a frame without it, and when its mesh or its count of bones changed. So a thing that jumps leaves the number out (0) for one frame, or takes a new one.
- Not only the visible draws count: submit a culled thing as always, and it has its motion when it comes into view.
- Materials whose vertex shader does more than transform and bones have a motion shader ([materials.md](materials.md), "The motion shader").
- Not in it: transparent draws, and meshes changed with `updateMesh` (only their transform counts).
- A camera that is drawn every second frame gets the motion of its camera over two frames, but that of the things over one.
- Several `endFrame` calls with one `timeSeconds` are one frame, unless a view with the same `historyId` is drawn again: then the time stands still, and it is a new frame.
- Cost: a full-screen draw, and for each thing that moved a draw whose vertex shader runs three times. Measured with 2000 draws at 1920×1080 (Apple GPU, upper bounds from `graphics_gpu_times`): 0.5 ms when nothing moved, 0.6 ms with 100 moving boxes or 100 skins of 64 bones, 1.75 ms when all 2000 moved, against 1.1 ms for the colour pass. In main memory 96 bytes per number and 64 per bone, twice (`stats().motionBytes`).
- Without such an effect, or without a `historyId`: no pass, no image, nothing stored.

The view block (`MaterialViewBlock_t`) carries view-projection, its inverse, camera position + time, lighting's fog (`LightingFrame_t::fog`) and the HDR target size. Object block (vertex b1) and bones (vertex b2) are pushed per draw; instanced draws read their matrices from the instance buffer.

`stats()`: views, submitted, visible and culled (item × camera view), batches (an instanced draw is one), instances, LOD draws (items drawn in colour passes with a LOD above 0), fallbacks, not drawn, draw calls, triangles, shadow views and shadow draw calls, surface and motion draw calls, the memory for the motion, debug lines, text glyphs, passes, meshes.

## World-space text

`submitText(WorldText_t)` lays the text out at once through `IText::layout` (`pixelSize` is the raster size, `height` the world size of one em, `maxWidth` wraps in world units, `align` inside the block, `pivot` the point of the block at the origin). The text plane is the transform's XY plane facing +Z; `billboard` keeps only the position (and the scale of the first column) and faces each view's camera in the vertex shader. Glyph quads become triangles grouped by atlas page; each page is an `R8` texture of the renderer's, created from the page pixels and then updated with `IText::changedRows(page, version)` (several drawers share the atlas). Drawn by the renderer's own pipeline (`assets/shaders/render_text.hlsl`): depth-tested, not depth-written, alpha-blended after the transparent queue, coverage for bitmap pages, a smoothed edge for SDF pages; in every view whose layer mask shows its `layer`.

## Debug lines

`submitDebugLine(from, to, colour)`: at most `kMaxDebugLines` per frame, drawn in every view's HDR target with a depth test and no depth write (`assets/shaders/render_debug.hlsl`).

## Camera (`engine/core/camera.hpp`)

`CCamera`: position + yaw / pitch, clamped by `clampViewAngles` (pitch ±89°). `setPerspective` builds a 0..1-depth projection; `view()`, `projection()`, `viewProjection()`, `forward()`, `right()`.

## Tests

`src/tests/e2e/window_test.cpp` (skipped without a display): a suite fixture wires platform window → graphics → shadercompiler + shaders → lighting → materials, postfx, visibility, text → renderer and draws until every shader is ready (with a timeout). Pixels are read back from render-to-texture views (`IGraphics::readTexture`). Cases: backend caps, meshes by handle, a bad mesh fails with an error, initialize needs its modules, an empty frame clears, an unlit box is drawn and counted, two views in one frame land in their viewports (layer masks), a texture and the swapchain in one frame, ten equal boxes are one instanced batch, a culled object is not drawn, the coarse mesh beyond the LOD distance, two views with different LODs, instancing with mixed LODs, a LOD beyond the list, unusable LOD meshes, a shadow with the camera view's LOD, a LOD picker in place of the distance rule, a lit and a shadowed pixel through the lit material and lighting, a transparent box blends over an opaque one, a skinned box moves with its bone, world-space text (and a billboard) draws pixels, a custom post effect changes the read-back, debug lines draw, stale handles are skipped, a frame the host began is drawn into and left open, the fixed cost of a scene without optional features. `ViewHistory.*`: the matrices of the last frame, a kept image that counts until a cut, a new size or a pause, two views and a shared id, the jitter (its sum, the picture, LODs and shadows without it), an id without an effect that wants it. `SceneDepth.*`: a transparent quad fades where it crosses an opaque box, is cut hard in one pass without the flag, three views of different sizes and projections in one frame, `render_scale` 0.5 and 2. `Surface.*`: normal, roughness and reflectance of the built-in materials, a game's own material with and without a surface shader (perspective, orthographic, instanced, skinned, dynamic, with a field of view of its own), holes, what is left out, a shader that reads lights, several views with `render_scale` 0.5, no effect: no pass, the last matrices and the jitter in the shader block, the recorded cost of 2000 draws. `Motion.*`: the vector of a box that moved a known distance (also with jitter, read by a compute pass, and with a moving camera), of one bone, of each instance, of a shader with time and a field of view of its own; `render_scale` and an orthographic camera; a still scene against depth and matrices; the sky; new things, cuts, ids that come back, a pause, shared ids, several `endFrame` calls; holes and hidden parts; materials without a motion shader; no effect: no pass, nothing stored; the recorded cost. `DynamicMesh.*`: 100 frames with an update in each, growing, shrinking, empty, over the limit, stale and static handles, both layouts and index types, the shadow of an updated mesh, transparent sorting after an update.
