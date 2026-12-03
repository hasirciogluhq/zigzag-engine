# Plan: engine foundation, graphics, shaders, text, rendering, retained GUI, debug UI, 2D games

Status: **built.** Every phase below (F, 0–10) is written and tested; the module pages under `docs/` describe what exists, and this page stays as the design record. Where the build differs from the text below:

- **Shader toolchain:** glslang (HLSL → SPIR-V) + SPIRV-Cross (→ MSL, reflection), not SDL_shadercross + DXC: DXC has no xmake package for macOS arm64. SPIR-V and MSL are produced; DXIL is not, so D3D12 has no shaders yet.
- **`graphics`:** commands are methods of `IGraphics` (no command-list object); uniforms are pushed per draw (no uniform buffers); types carry a `Gpu` prefix.
- **`lighting`:** the sun is a directional light the game creates, not part of an environment; 3D light data and `lighting.hlsli` belong to `lighting.dll`, fog stays in the renderer's view block.
- **`render2d`:** draws through `draw2d` only, so sprites have no custom materials yet.
- **GUI input:** plain calls (`pointerMove`, `key`, ...) plus `gui::feedInput(gui, platform, events)`; the platform's single raw-event hook stays with `debugui`.

Still open (not built):

- DXIL / D3D12 shaders; running on Windows, Linux and phones (written for, never built there).
- `postfx`: auto exposure, SSAO, motion blur, TAA (they need velocity, normals or history the renderer does not produce).
- `lighting`: reflection probes are data only; nothing renders or samples them. Point-light shadows only at the highest quality.
- `render`: no depth prepass; a view that covers part of its target costs one extra copy; lighting is prepared twice for views after the first.
- `render2d`: point lights only (no normal maps, no shadow casters), no custom sprite materials, image-collection tilesets and object / image layers are not drawn.
- `gui`: no multi-line text input; one fixed row height in lists.
- `text`: simple line-breaking rules (not full UAX #14).
- `assets`: models must be single files (`.glb`); `loadMesh` / `loadSkinned` have no async form.
- The two sample host loops of phase 10 exist as text ("Who draws what" in [architecture.md](architecture.md) and the wiring sections of each module page), not as runnable samples: the engine has no executables.

The original proposal follows. Three parts:

- **Foundation:** today's `engine.dll` (a linked bag of helpers) is split into `core.dll` (the linked foundation) and a real `engine.dll` module (the runtime: `EngineToServer001` / `EngineToClient001` move into it, `session.dll` disappears), plus four new modules: `compression`, `files`, `animation`, `world`.
- **Drawing:** today's `render.dll` + `ui.dll` pair becomes twelve modules.
- **2D:** two more modules so the engine runs 2D games as a first-class case (sprites, tilemaps, 2D physics, 2D camera, 2D GUI).

No backward compatibility: the old layout is removed as each phase lands.

## Why

Today two modules do everything:

- `render.dll` holds the GPU device layer (`render/rhi/`), the shader sources (hand-written MSL in a `.cpp`, Metal only), and the scene renderer.
- `ui.dll` holds Dear ImGui and reaches into the renderer's native device (`IRenderer::nativeDevice()`), so GPU code lives in two modules. The third-party GUI it used to host has been deleted; until `gui.dll` exists the engine has no player-facing UI.

Consequences: shaders work on one platform, three pieces of code draw on the GPU in three different ways, nothing compiles in the background, and the debug UI cannot be left out of a build.

And the engine is 3D only: there is no sprite, no texture atlas, no tilemap, no 2D camera and no 2D physics. A 2D game would have to fake all of it with 3D meshes.

## Target modules

The split below is the engine's own, not the list the request started from. A piece becomes its own module when at least one of these holds, and stays inside another module otherwise:

1. **It can be absent.** A shipped game, a dedicated server or a 2D game must be able to leave it out (`shadercompiler`, `debugui`, `render`, `render2d`).
2. **More than one module needs it.** Shared code lives below its users, never copied into them (`graphics`, `shaders`, `draw2d`, `text`).
3. **It wraps a heavy library** whose build and headers should stay in one place (`shadercompiler`: DXC; `text`: FreeType + HarfBuzz; `physics2d`: Box2D).
4. **It could be replaced whole** without its users changing (`graphics` for another backend, `gui`).

The scene renderer itself is split four more ways (decided by the project owner; each also passes the rules above): **materials** and **post-processing** are needed by both the 3D and the 2D renderer (rule 2), **lighting** can be replaced whole, forward today and clustered or deferred later (rule 4), and **visibility** is pure CPU that a dedicated server also needs for network relevance (rules 1 and 2). What is left in `render` is the frame: it asks the others and draws.

Considered and rejected: a separate `sprites` or `tilemap` module (they only ever change together with the 2D renderer: they stay in `render2d`); merging `draw2d` into `graphics` (a batcher is not a device) or into `render2d` (the GUI would then depend on the 2D world renderer); merging `gui` and `debugui` (one must be removable, the other must not).

| Module | Interface | Owns | Does not do |
| --- | --- | --- | --- |
| `graphics.dll` | `Graphics001` | The GPU: device, swapchain, buffers, textures, samplers, pipelines, render targets, command recording. The only module that touches SDL_GPU. | Anything about scenes, materials or UI |
| `shaders.dll` | `Shaders001` | The shader **library** every drawing module asks: names → bytecode + reflection, variants, the disk cache, hot reload. Always present. | Compiling (it asks `shadercompiler` when there is one), creating GPU objects (it hands bytecode to `graphics`) |
| `shadercompiler.dll` | `ShaderCompiler001` | The **toolchain**: HLSL source → bytecode for a backend + reflection + errors. A pure function over bytes; holds no state. Optional: a shipped game runs from the cache without it. | Caching, files, hot reload, anything GPU |
| `text.dll` | `Text001` | Fonts and text for everyone: font loading, fallback chains, shaping (HarfBuzz), rasterizing (FreeType), line breaking and measuring, the glyph atlas (bitmap + SDF) | Drawing (it returns positioned glyph quads + an atlas image), widgets |
| `materials.dll` | `Materials001` | What a surface looks like: material templates (shader + typed parameters + render state), instances, parameter blocks and texture sets, variant keys, pipeline cache, hot reload. Used by `render` and `render2d`. | Deciding when or in what order things draw, lights |
| `lighting.dll` | `Lighting001` | Lights and shadows: the light set, light culling into clusters, shadow views and the shadow atlas, environment lighting (sky, ambient, reflection probes), the GPU buffers shaders read them from | Drawing meshes (it tells the renderer which shadow views to draw) |
| `visibility.dll` | `VisibilityFactory001` | What can be seen: a spatial structure of bounds, frustum / distance / occlusion culling, LOD selection, for any number of views (cameras, shadow views, 2D cameras). Pure CPU on `threads`, no GPU. Also usable on a server (who is relevant to whom). | Drawing, owning the objects |
| `postfx.dll` | `PostFx001` | The image after the scene: an ordered effect stack (exposure, bloom, tonemap, colour grading, vignette, anti-aliasing, depth of field, motion blur, ambient occlusion, custom effects from a shader), per-camera settings and blend volumes. Used by `render` and `render2d`. | Drawing the scene, UI |
| `render.dll` | `Renderer001` | The 3D frame: scene submission, render targets, pass order, sorting, batching and instancing, skinning, debug lines. It asks `visibility` what to draw, `materials` how, `lighting` with what light, and hands the result to `postfx`. | Device code, shader compiling, material / light / culling / effect logic, any 2D / UI drawing |
| `draw2d.dll` | `Draw2D001` | The one low-level 2D drawer: batched textured triangle lists with scissor, clip masks and transform, its own pipelines and texture cache. `gui`, `debugui` and `render2d` all draw through it. | Layout, widgets, input, sprites, fonts |
| `gui.dll` | `Gui001` | The engine's **own** retained-mode GUI, written in C++: widget tree, layout, styles, text, animation, data binding, events, focus, navigation | GPU work (it emits draw lists for `draw2d`), SDL, deciding what a button does |
| `debugui.dll` | `DebugUI001` | Dear ImGui adapted to the engine: context, input through ImGui's official SDL3 backend fed by the platform's event hook, drawing through `draw2d`, a panel registry and the engine's built-in panels | Anything the player sees; it can be absent |
| `render2d.dll` | `Renderer2D001` | The 2D scene renderer: sprites, atlases, tilemaps, layers and sorting, 2D camera, 2D text, 2D lights, 2D debug shapes. Draws through `draw2d`. | Game rules, physics, GUI |
| `physics2d.dll` | `Physics2DFactory001` | 2D collision and rigid bodies (Box2D): shapes, bodies, joints, queries, contact events | Drawing, deciding what a hit means |

2D pieces that are not new modules (they extend what exists):

| Where | What |
| --- | --- |
| `assets.dll` | Images, sprite atlases (packed sheets + frame data), tilemaps (Tiled `.tmj`), sprite animations (Aseprite `.json`) |
| `core.dll` | Pure 2D math and data: `CCamera2D`, tile coordinate math, 2D transforms, rect / circle tests, frame-clip data types. No module needed, unit-testable. |
| `animation.dll` | Sprite frame animation playback (`anim2d`) |
| `particles.dll` | A 2D emitter mode producing sprites instead of 3D quads |
| `gui.dll` | Already 2D; the same module serves 2D and 3D games |

What each kind of program loads:

| Program | Loads | Leaves out |
| --- | --- | --- |
| 3D game, development | `graphics`, `shaders`, `shadercompiler`, `materials`, `lighting`, `visibility`, `postfx`, `render`, `draw2d`, `text`, `gui`, `debugui` | `render2d`, `physics2d` (unless wanted for HUD sprites, minimaps) |
| 2D game, development | `graphics`, `shaders`, `shadercompiler`, `materials`, `visibility`, `postfx`, `draw2d`, `text`, `render2d`, `physics2d`, `gui`, `debugui` | `render`, `lighting`, `physics` |
| Shipped game | the same minus `shadercompiler` and `debugui` | |
| Dedicated server | `visibility` if it wants relevance culling, `physics` / `physics2d` | everything that draws |

Who needs whom (handed in by the host as interface pointers; modules still never link each other):

```
shadercompiler (optional) ──► shaders (+ threads: compile jobs, cache)

platform ──► graphics
graphics + shaders ──► materials
graphics + shaders ──► lighting
graphics + shaders ──► postfx
graphics + shaders ──► draw2d
threads            ──► visibility

materials + lighting + visibility + postfx ──► render   (+ text for world-space text)
materials + visibility + postfx + draw2d + text ──► render2d (+ assets for atlases and maps)
draw2d + text ──► gui      (+ platform input)
draw2d ────────► debugui  (+ platform input, vars, log, threads; ImGui brings its own font code)

text, visibility, physics2d: stand alone (no GPU, no window; testable without a display)
```

Layers, bottom to top: **device** (`graphics`) → **shared drawing services** (`shaders`, `text`, `draw2d`) → **rendering features** (`materials`, `lighting`, `visibility`, `postfx`) → **renderers** (`render`, `render2d`) and **UIs** (`gui`, `debugui`). A module only receives interfaces from layers below it; modules in the same layer never know each other.

Frame order: `render` asks `visibility` per view, draws shadow views for `lighting`, draws the 3D scene with `materials`, and `postfx` resolves it into the swapchain image (in a 2D game `render2d` does the same without `lighting`), then `draw2d` draws the `render2d` lists (the 2D world), then the `gui` lists, then the `debugui` lists, then `graphics` presents.

## Foundation: `core.dll`, `engine.dll` and four modules

Today `src/engine/engine` builds `engine.dll`, which is not a module at all: it has no interface, other modules link it, and it holds unrelated things (camera math, a font atlas, a config reader, gzip, pose math, pawn / controller on EnTT, the asset path search). Meanwhile the thing a game actually talks to as "the engine" (`EngineToServer001`, `EngineToClient001`: joining, inputs, snapshots, messages) lives in `session.dll`.

Target:

| Module | Kind | Interface | Owns |
| --- | --- | --- | --- |
| `core.dll` (`src/engine/core/`) | shared, **linked** by modules and hosts (the one library besides `interface` that is linked, not loaded) | headers | Pure shared types and math, nothing else: mesh and vertex types, tick constants, `CCamera` / `CCamera2D`, ray tests, primitive meshes, 2D rect / circle / tile math, animation **data** types (skeleton, clip, pose), launch options, process exit and log binding. |
| `engine.dll` (`src/engine/engine/`) | shared, loaded | `EngineFactory001` → `IEngineToServer`, `IEngineToClient` (moved from `session.dll`; a factory, so a process holds as many ends as it needs) | **The runtime.** Everything that goes over the wire between a game's client and server passes through it: joining, inputs and moves, snapshots, messages, console, replicated variables, resume. It is handed `network`, `vars`, `replication`, `compression` by the host. Later the natural home of the tick loop and frame timing (`Engine001`), not in this plan. |
| `compression.dll` | shared, loaded | `Compression001` | One interface over ready-made codecs: **zstd**, **LZ4**, **gzip**, **zlib (deflate)**, **Brotli**. Stateless. |
| `files.dll` | shared, loaded, **bound to every module** like log and threads | `Files001` | The virtual file system: mounted folders and pack files with priority, reading (sync and as jobs), a write root, listing, **file watching** for hot reload. |
| `animation.dll` | shared, loaded | `Animation001` | Animation as a system: sampling, blending, layers and masks, crossfades, state machines and blend trees as data, root motion, clip events, IK, 2D frame animation, many characters in parallel. |
| `world.dll` | shared, loaded | `WorldFactory001` | Entities and what links them: handles, transform hierarchy, names and tags, pawn / controller (possess, take over, spectate). EnTT stays inside. |

Rule for `core.dll`: a thing lives there only if it is **pure** (no state, no files, no threads), **light** (no third-party library except glm) and **shared** (at least two modules use it). Everything else is a module. Reason: every module links `core`, so anything added to it is paid by all of them, the dedicated server included.

Where today's `engine.dll` contents go:

| Today (`src/engine/engine/...`) | Goes to |
| --- | --- |
| `core/types`, `camera`, `ray`, `primitives`, `launch_options`, `engine_log` | `core.dll` (`bindEngineLog` → `bindCoreLog`) |
| `anim/skinned_model.hpp` data types | `core.dll` |
| `anim/skinned_model.cpp` (`findClip`, `evaluate`) | `animation.dll` |
| `ecs/control` (pawn / controller) | `world.dll`; the `entt::registry&` free functions become `IWorld` methods on entity handles |
| `net/gzip` | `compression.dll`; zlib leaves the foundation |
| `core/asset_path` (`findAssetPath`) | `files.dll`; every caller (`assets`, `audio`, UI, fonts) asks `files::` instead |
| `core/config` (`key value` file reader) | **deleted**: `vars.dll` already reads config files |
| `core/font` | `text.dll` (decision 10) |
| `src/engine/session/*` | `engine.dll`; the `session` target and folder are deleted |

Decisions for this part:

- **`engine.dll` stays and becomes real.** The name now means what a game expects: the module you send inputs to and receive the world from. No interface changes in the move; games only load `engine` instead of `session`.
- **`core` is linked, `engine` is loaded.** The rule "modules never link each other" keeps its single exception, which moves from `engine` to `core`.
- **`files` is a bound service** (a third `Bind*` export next to `BindLog` and `BindThreads`), because every module that loads anything needs it and passing it through every `initialize` would touch every interface. Without `files.dll` the header-only helpers fall back to today's behaviour (walk up from the working directory to an `assets/` folder), so unit tests need no module.
- **Codecs are libraries, never ours:** zstd (default: best ratio per millisecond), LZ4 (fastest, for per-frame data), zlib for gzip / deflate (interchange with other tools), Brotli (web-style assets). `detect()` recognises a format by its magic bytes; `decompress` always takes a maximum output size, so a hostile packet cannot expand without limit.
- **`world` hides EnTT.** Entities cross the interface as plain integer handles; EnTT's type ids are not safe across DLLs on every platform, and an interface must not force a library on its users. A game that wants its own ECS keeps it and stores its key in the entity's user data.
- **Animation data in `core`, animation behaviour in `animation.dll`.** Loaders (`assets`) and the renderer need the types without loading the system; the server can load `animation` for hit boxes and leave everything that draws out.

### Interfaces for this part

**`ICompression`**

- `compress(codec, bytes, level)` → bytes or an error; `decompress(codec, bytes, maxOutput)`; `decompressAny(bytes, maxOutput)` using `detect(bytes)`
- `levels(codec)` (min, default, max), `bound(codec, size)` (worst-case output size)
- zstd dictionaries: `trainDictionary(samples)`, `compressWith(dictionary, ...)`: small packets and small asset files compress far better with one
- Streams for large files: `createCompressor(codec, level)` / `createDecompressor(codec)` with `write(chunk)` / `finish()`; `destroy`
- Stateless calls are safe from any job

**`IFiles`**

- Mounts: `mount(folder or pack, {priority, mount point})`, `unmount`, `mounts()`; `mountAssetsUpward()` reproduces today's search (every `assets/` folder from the working directory upward, nearest first)
- Read: `exists`, `find(relative)` → the real path (for libraries that insist on one), `read(relative)` → bytes, `readText`, `readAsync(relative)` → a job whose result arrives on the main thread, `size`, `modified`
- Write: `setWriteRoot(folder)` (saves, caches, config), `write(relative, bytes)` through a temporary file and a rename, `remove`
- `list(folder, pattern)` merged across mounts
- Packs: one archive file mounted like a folder (zstd-compressed entries through `ICompression`, an index at the end), `buildPack(folder, file)` for shipping
- Watching: `watch(relative or folder)` → `WatchId_t`; changes are collected in a job and handed out by `nextChange()` during `pump()`. This is the one mechanism behind every hot reload in the plan (shaders, materials, GUI layout files, models).
- Variables: `fs_watch`, `fs_watch_interval`
- Paths are always relative with `/`; `..` and absolute paths are refused (a document or a server message can never name a file outside the mounts)

**`IAnimation`**

- Pure calls (any job): `findClip`, `sample(model, clip, time, out pose)`, `blend(a, b, weight, out)`, `additive`, `mask(pose, bone mask)`, `skinMatrices(model, pose, out)`
- **Animators** (one per character, created from a model): layers with weights and bone masks; `play(layer, clip, {fade, speed, loop})`, `crossfade`; parameters (`setFloat / setBool / trigger`) that drive a **graph** loaded as data (states, transitions with conditions, 1D / 2D blend trees); `update(dt)`; `pose()` / `skin()`
- `updateAll(animators[], dt)`: every character in parallel on the shared pool
- Root motion: the root's movement since the last update, taken out of the pose and returned, so the game (or the server) moves the character
- Clip events: named markers on a clip's timeline, returned as events the game polls (footsteps, hit frames)
- IK: two-bone (feet, hands) and look-at, applied after the graph
- 2D: frame clips (`anim2d`: frames with durations, loop / ping-pong / once, frame events) through the same animator idea
- The engine still never decides which clip plays: the game sets parameters or calls `play`; the graph is the game's data

**`IWorld`** (a factory: one world per `createWorld`, a client and a server each have their own)

- Entities: `create`, `destroy` (clears every link first), `alive`, `count`, `EntityId_t` = index + generation
- Per entity: name, tags (bit mask), a `uint64` user data slot, enabled flag
- Transform hierarchy: `setParent`, `parent`, `children`, `setLocal(transform)`, `local`, `world` (matrices cached and updated only for moved subtrees), 2D and 3D alike
- Control (today's `control::` functions, same rules): `makePawn`, `createController(protectsPawn)`, `possess`, `unpossess`, `pawnOf`, `controllerOf`, `setViewTarget`, `clearViewTarget`, `viewTarget`
- Queries: by tag, by name, children of; iteration as arrays of handles
- Events the game polls: created, destroyed, parent changed, possessed, released
- No game components in the engine: what an entity *is* stays the game's

## Decisions (mine; say so if you want another)

1. **Shader language: HLSL, compiled with SDL_shadercross** (DXC → SPIR-V, SPIRV-Cross → MSL / DXIL). One source for Metal, Vulkan and D3D12, and it is the tool SDL_GPU is designed around. Alternative considered: Slang (better language, heavier dependency). Phase 0 checks that the package builds on our platforms before anything depends on it.
2. **Retained GUI: our own, in C++** (decided by the project owner; the third-party GUI library is already gone from the source and the build). We write the GUI itself (tree, styles, widgets, events, binding, animation). We do **not** write the three solved sub-problems under it, and take libraries for those: **Yoga** for flexbox layout, **FreeType + HarfBuzz** for font rasterizing and text shaping (kerning, ligatures, Turkish and other scripts), **SheenBidi** for right-to-left text. Yoga sits inside `gui.dll`; the text libraries sit inside `text.dll`, because the 2D renderer and world-space text need the same fonts. None of them appears in an interface.
3. **One low-level 2D drawer (`draw2d`) under everything flat:** the retained GUI, the debug UI and the 2D world renderer all hand it triangle lists, instead of each bringing its own GPU code. This is the "module the retained UI needs for rendering".
4. **Debug UI: official input backend, our drawing.** `imgui_impl_sdl3` stays for input (IME, key maps, gamepads, cursors, clipboard are the hard, well-tested part; rewriting them gains nothing) and is fed from the platform's event hook, never by polling. `imgui_impl_sdlgpu3` goes away: drawing goes through `draw2d`, so there is one path to the GPU and `debugui` never sees the device. ImGui stays a dependency of `debugui.dll` only. This follows "Who owns SDL" in [architecture.md](architecture.md).
5. **Everything slow is a job** on `threads.dll`: shader compiling, pipeline creation, texture decoding, atlas and map loading, document loading. The main thread only does the final GPU step (`threading::runThen`).
6. **2D is its own renderer and its own physics, not a mode of the 3D ones.** `render2d` sorts by layer and draws batched quads; it shares nothing with shadow maps and HDR passes. Both sit on the same `graphics` + `draw2d`, so there is still one way to reach the GPU.
7. **2D physics: Box2D** (v3), behind `Physics2DFactory001`, mirroring how Jolt sits behind `PhysicsFactory001`. Not Jolt with a locked axis: 2D games need 2D shapes, one-way platforms, pixel-scale tuning and cheap queries.
8. **Formats from existing tools, not our own:** Tiled for maps, Aseprite / TexturePacker JSON for atlases and animations. The engine reads them; it ships no editor.
9. **The shader compiler is its own optional module.** `shaders.dll` is small and always there; the toolchain (large, slow to build, useless on a player's machine) is `shadercompiler.dll`. Without it `shaders` serves the cache and reports a missing shader as an error. The same compiler module can later back an offline "cook all shaders" step with no new code.
10. **`engine/engine/core/font.*` is replaced by `text.dll`.** Today's baked ASCII + Latin atlas and `font::buildTextMesh` go away; world-space text asks `IText` for glyph quads like everything else.
11. **Rendering features talk in batches, never per object.** Splitting the renderer puts module borders on the hottest path of the engine; a virtual call per object per frame would cost more than the split gains. Every call across these borders takes and returns arrays (`cull(view, out visible[])`, `bind(materials[])`, `lightsFor(clusters)`), handles are plain integers, and shared GPU data (light buffers, material blocks) is passed as `graphics` handles, not copied.
12. **`render` owns no look and no policy.** If a change is about how a surface looks it belongs in `materials`; how the image is finished, in `postfx`; what light arrives, in `lighting`; what is skipped, in `visibility`. `render` only orders the work. `render2d` follows the same rule.

## Interfaces (shape, not final signatures)

**`IGraphics`** (today's `IRhiDevice` promoted to a module interface, plus what the others need)

- `initialize(surface)`, `resize`, `beginFrame` → `acquireSwapchain`, `present`, `lastError`, `stats`, `capabilities` (formats, limits, backend name)
- Resources as handles: `createBuffer / Texture / Sampler / Shader(bytecode) / Pipeline`, `destroy*`, `updateBuffer`, `uploadTexture`
- Commands: `beginRenderPass(targets, clear)`, `bindPipeline`, `bindVertexBuffers`, `bindTextures`, `pushUniforms`, `setScissor`, `setViewport`, `draw`, `drawIndexed`, `endRenderPass`, `blit`
- Deferred destruction (a resource used by the frame in flight dies after it), debug names and groups

**`IShaders`**

- `load(name, {stage, defines})` → `ShaderId_t` at once; the bytecode arrives later. `state(id)`: `kCompiling`, `kReady`, `kFailed` (+ error text with file and line)
- `bytecode(id, backend)`, `reflection(id)` (inputs, uniform blocks, textures), `onChanged(callback)` for hot reload
- Disk cache keyed by a hash of source + includes + defines + compiler version; a shipped build runs from the cache alone
- `setCompiler(IShaderCompiler*)` (may be null); `compileAll(list)` to fill the cache ahead of time
- Variables: `shader_hot_reload`, `shader_cache`, `shader_cache_dir`, `shader_debug_info`

**`IShaderCompiler`** (stateless, callable from any job)

- `compile({source, entry, stage, defines, target backend, debug info}, includeFn)` → `{bytecode, reflection, errors with file and line}`
- `version()` (part of the cache key), `targets()` (which backends this build can produce)

**`IText`**

- Fonts: `loadFont(bytes or path, face index)` → `FontId_t`, `createFamily({fonts...})` for fallback (Latin → CJK → emoji), metrics
- `shape(family, utf8, {size, direction, language, features})` → positioned glyph runs; `layout(runs, {width, wrap, align, ellipsis, line height})` → lines with glyph quads and atlas UVs; `measure(...)`; caret and selection geometry for text input (index ↔ position)
- Glyph atlas: grows on demand, bitmap or SDF per font, `atlasPages()` + dirty rectangles so the drawer uploads only what changed
- No GPU and no window: rasterizing runs in jobs, results are plain data

**`IMaterials`**

- **Templates:** `createTemplate({shader, parameters (name, type, default), textures, render state: blend, depth, cull, queue})`, also loaded from material files (jobs, hot reload). Built-in templates: lit (PBR metallic-roughness), unlit, rim-lit, sprite, sprite-lit, sky.
- **Instances:** `create(template)`, `setFloat / setVec / setColor / setTexture(name, ...)`, `destroy`. Instances of one template share its pipeline; only the parameter block differs.
- **For renderers:** `prepare(materials[], pass)` → for each a pipeline handle, a parameter block and a texture set, plus a sort key (so the renderer batches without knowing what a material is); variants per pass (shadow, depth, colour) and per feature (skinned, instanced) come from `IShaders`.
- A material whose shader is still compiling resolves to a fallback until it is ready; a failed one to an error material, with the reason in `lastError`.
- Stats: templates, instances, pipelines, variants.

**`ILighting`**

- Lights as handles: directional, point, spot (colour, intensity, range, cone, casts shadows), `set`, `destroy`; or per-frame `submit(light)` for short-lived ones.
- Environment: sky, ambient (colour or spherical harmonics), reflection probes, fog parameters.
- Per frame: `prepare(view, depth range)` → light culling into clusters (jobs), the list of **shadow views** the renderer must draw (cascades for the sun, faces for point lights, with their atlas rectangles), and after that the GPU handles shaders bind (light buffer, cluster buffer, shadow atlas, shadow matrices).
- Variables: `light_max`, `shadow_quality`, `shadow_distance`, `shadow_cascades`, `shadow_atlas_size`.
- The technique is inside: forward clustered first; a deferred path later changes this module and the lit material template, not the renderer's users.

**`IVisibility`** (a factory: one `IVisibilityWorld` per scene, like physics worlds)

- Objects as handles: `add(bounds, flags, layer mask, LOD distances)`, `move(handle, bounds)`, `remove`; static and dynamic sets (a BVH for static, loose grid for dynamic).
- `cull(views[], out visible[] per view)`: frustum, distance, layer mask, optional occlusion (software depth buffer from marked occluders), LOD index per visible object; runs across workers and returns arrays.
- Queries for non-rendering users: `inSphere`, `inBox`, `inFrustum` (network relevance, audio, gameplay).
- 2D: the same world with flat bounds; `render2d` uses it for sprites and tilemap chunks.
- Stats: objects, tested, visible, occluded, time.

**`IPostFx`**

- A **stack per camera**: ordered effects, each with typed settings and an enabled flag; built-ins: exposure (manual / auto), bloom, tonemap (ACES, Reinhard, neutral), colour grading (LUT + lift / gamma / gain), vignette, chromatic aberration, film grain, FXAA / TAA, depth of field, motion blur, SSAO, plus 2D-oriented ones (pixelate, CRT, outline, palette).
- **Custom effects:** `registerEffect({name, shader, parameters, inputs: colour / depth / normals / velocity, where in the order})`; the game adds its own without touching the engine.
- **Volumes:** global and bounded volumes with priority and blend distance; the stack's settings are blended by camera position. The engine does the blending, the game decides the values.
- `render(input targets, output target, camera)`: owns its intermediate targets (pooled, resized with the output), HDR in, swapchain format out.
- Variables: `postfx_enable`, `postfx_quality`, one enable per built-in effect.

**`IRenderer`** keeps the frame: `beginFrame`, `setView` (several views per frame: split screen, render-to-texture), `submit({mesh, material, transform, bones, visibility handle})`, `submitDebugLine`, `endFrame`, `stats`. Meshes stay here (they are geometry, not look). It loses `nativeDevice()`, `setOverlay()`, `createMaterial`, `setEnvironment`, `submitLight` and `setPostProcess`: those now live in the modules above.

**`IDraw2D`**

- `createTexture / updateTexture(rect) / destroyTexture` (glyph atlas pages from `text` are ordinary textures here)
- `submit(list)` where a list is vertices + indices + commands (texture, scissor, clip, transform); `flush(target)` once per layer
- Stats: draw calls, vertices, texture switches

**`IGui`**

A retained tree: the game builds it once and changes it; the module lays it out, draws it and routes input every frame. Nothing is rebuilt per frame.

- **Tree:** widgets are handles (`WidgetId_t`: index + generation, like renderer resources), never pointers. `create(type, parent)`, `destroy`, `reparent`, `setOrder`, `find(name)`. Several roots ("screens": HUD, pause menu, a world-space panel), each with its own size, scale and input priority.
- **Two ways to build it, one tree:** the C++ API, and layout files (a plain declarative format read with a ready-made parser; a file describes widgets, the styles they use and the names the game refers to). Files load as jobs and hot reload.
- **Styles:** typed properties (size, margin, padding, flex, colour, border, radius, image / nine-slice, font, opacity, transform), set per widget or through named style classes in a style sheet; states `hover`, `pressed`, `focused`, `disabled`, `checked`; inheritance for text properties; theme variables (one place for colours and sizes). No CSS engine: no selectors beyond class + state.
- **Layout:** flexbox (Yoga): row / column, wrap, grow / shrink, gap, alignment, absolute positioning, min / max, percent; anchors for HUD corners; safe-area insets; design resolution with `dp` scaling. Only dirty subtrees are laid out again.
- **Widgets:** panel, label, image, button, toggle, checkbox, radio, slider, progress bar, text input (selection, clipboard, IME), dropdown, scroll view, **virtualized list** (thousands of rows, only visible ones exist), grid, tabs, tooltip, modal, plus `custom` (the game supplies a draw callback that emits a draw list).
- **Text:** through `IText` (shaping, wrapping, alignment, ellipsis, fallback, glyph atlas); the GUI adds rich spans (colour, weight, inline icons) and the editing behaviour on top.
- **Animation:** transitions on any numeric / colour property (duration, delay, easing) and keyframe tracks; driven by `update(dt)`.
- **Data binding:** named models with typed fields the game sets; bound properties and list views follow. One-way by default, two-way for inputs.
- **Events out:** clicks, value changes, submits, focus changes as events the game polls (like `IUI::nextAction` today), each carrying the widget's name and user data. The engine never decides what a button does.
- **Input in:** platform events through the event hook; hit testing, capture, bubbling, focus, tab order, gamepad / keyboard spatial navigation, text input, drag and drop, `wantsMouse()` / `wantsKeyboard()`.
- **Drawing:** one draw list per root for `draw2d`, rebuilt only for dirty widgets, clipped by scissor / rounded masks, batched by texture.
- **Other:** localization hook (key → text from the game), accessibility data per widget (role, label) for later screen-reader support, a debug inspector panel in `debugui` (tree, computed layout, styles), variables `gui_scale`, `gui_debug_bounds`.

**`IDebugUI`**

- `beginFrame / endFrame`, `visible`, `wantsMouse / wantsKeyboard`
- `context()` + allocator functions for modules or games that call ImGui directly
- `registerPanel(name, drawFn, user)`, a menu bar listing the panels, layout saved to a file
- Built-in panels: **variables** (generated from `IVars::list()`: the missing item 7 of the netcode work), console (`IVars::execute` + completion), log viewer, threads (`IThreads::stats`), network / session, renderer stats, shader list with compile errors
- Variables: `debugui_enable`, `debugui_scale`

**`IRenderer2D`**

- Units: world units with a `pixelsPerUnit` setting; +Y up by default (a setting flips it for screen-style games). Pixel-perfect mode snaps the camera and sprites to whole pixels and scales by integers.
- Resources as handles: `createTexture`, `createAtlas(texture, frames)`, `createTilemap(desc)`, `createFont`
- Every frame: `beginFrame`, `setCamera(CCamera2D)` (position, zoom, rotation, viewport; several cameras per frame for split screen and minimaps), then `submitSprite({atlas, frame, position, rotation, scale, pivot, color, flip, layer, order})`, `submitTilemap(map, layer range)`, `submitText(font, text, ...)`, `submitLight(...)`, `submitLine / Rect / Circle` (debug), `endFrame`
- Sorting: layer first, then `order`, then optional Y-sort per layer (top-down games); batching by texture inside that order
- Tilemaps: chunked so only visible chunks are drawn; animated tiles; several layers; a tile can be changed at runtime
- Parallax per layer, nine-slice sprites, tinting and additive blending; a sprite's look is a material from `IMaterials` (the sprite templates, or the game's own)
- Culling through `IVisibility` (sprites and tilemap chunks), the finished image through `IPostFx` (the same stacks and custom effects as 3D)
- 2D lights (later step of the phase): ambient colour + point / spot lights, optional normal maps and shadow casters. A different technique from 3D lighting (no clusters, no shadow atlas), so it lives here and not in `lighting.dll`; it moves out only if it grows a second user.
- Stats: sprites, batches, visible chunks

**`IPhysics2D`** (one world per `createPhysics2D`, like `IPhysics`)

- Bodies: static / kinematic / dynamic; shapes: box, circle, capsule, polygon, edge chain; density, friction, restitution, sensors, collision layers and masks
- `step(dt)` with fixed substeps; gravity and iteration counts as variables on the given `IVars`
- Queries: ray cast, shape cast, overlap (point, box, circle), all filtered by layer
- Contacts as events the game polls (`begin`, `end`, `hit` with impulse); the engine never decides what a contact means
- A kinematic **character mover** for platformers and top-down games (move-and-slide, slopes, one-way platforms, ground check)
- Tilemap collision: build static shapes from a tile layer, merged into chains so there are no seams
- Joints: revolute, prismatic, distance, weld, wheel, mouse
- Debug draw as lines handed to `IRenderer2D` by the host

**2D in `core.dll`** (pure, no module): `CCamera2D` (world ↔ screen, follow with dead zone and smoothing, bounds, shake), tile math (world ↔ tile for orthogonal, isometric and hex grids), `Rect_t` / circle helpers, frame-clip data types. Frame animation playback (`anim2d`) is in `animation.dll`.

## Phases

Each phase ends with the engine building, `xmake test` green, and its docs page written. File moves come first (`git mv`), behaviour changes after.

### Phase F: the foundation (independent of every phase below; do it first)

Nothing here needs a GPU, and every later phase is simpler once it is done (hot reload needs `files`, the shader cache needs `files` + `compression`, 2D animation needs `animation`).

- **F1. `core.dll` (moves only).** `git mv src/engine/engine/{core/*,api.hpp}` → `src/engine/core/`, target `engine` → `core`, `ENGINE_API` → `CORE_API`, includes `engine/engine/core/x.hpp` → `engine/core/x.hpp`. No behaviour change; tests stay green.
- **F2. `engine.dll` becomes the runtime (moves only).** `git mv src/engine/session/*` → `src/engine/engine/`, the `session` target is deleted, tests and docs load `engine`. Interfaces unchanged.
- **F3. `compression.dll`.** zstd, LZ4, zlib, Brotli packages; `gzip::` and its unit test are deleted. Tests: round trip per codec and level, empty and large inputs, corrupt input fails cleanly, `maxOutput` stops a bomb, `detect` names each format, a stream gives the same bytes as one call, a dictionary shrinks small inputs, calls from many jobs at once.
- **F4. `files.dll`.** `BindFiles` + `startFiles` beside the log and thread helpers; `findAssetPath` deleted and its callers moved to `files::`. Tests: mount priority, a later mount shadows an earlier one, `..` and absolute paths refused, write is atomic, list merges mounts, async read arrives on the main thread, a changed file is reported once, a pack built from a folder reads the same bytes, modules still find assets with no `files.dll`.
- **F5. `animation.dll`.** First the existing pose math moves out unchanged (`anim_test` becomes an e2e test with the same numbers), then animators, layers and masks, the graph, root motion, events, IK, `updateAll`, `anim2d`. Tests: the moved ones, crossfade weights over time, a masked layer changes only its bones, graph transitions fire on parameters, root motion sums to the clip's displacement, events fire once per loop, two-bone IK reaches a reachable target and stretches straight toward an unreachable one, `updateAll` equals one-by-one updates.
- **F6. `world.dll`.** `control_test` becomes an e2e test with the same cases on handles; then hierarchy, names / tags, queries, events. Tests: the moved ones, a stale handle is refused after destroy, child world matrices follow the parent, destroying a parent destroys or releases children as asked, destroy clears possession, two worlds are independent.
- **F7. Clean-up.** `core/config` deleted (with its test), docs rewritten (`architecture.md` module table and the "who links what" rule, `gameplay.md`, `animation.md`, `session.md` → the engine page, new `files.md`, `compression.md`, `world.md`), `CLAUDE.md` layout and rules.

### Phase 0: checks (small)

- Build SDL_shadercross (and DXC) through xmake on macOS; confirm Windows and Linux packages exist. If it cannot be packaged, stop and re-decide the shader toolchain.
- Write the HLSL versions of two existing shaders and compare the output with today's MSL by eye.

### Phase 1: `graphics.dll`

- Move `render/rhi/*` to `src/engine/graphics/`, promote `IRhiDevice` to `interface/i_graphics.hpp`, expose `Graphics001`.
- `render.dll` and `ui.dll` receive `IGraphics*` from the host instead of creating / borrowing a device. `IRenderer::nativeDevice()` is deleted.
- Add what is missing for the later phases: scissor, deferred destruction, capabilities, debug names.
- Tests: device creation, buffer / texture round trips, a pipeline that draws one triangle into an off-screen target and reads the pixel back (skipped without a display).

### Phase 2: `shadercompiler.dll` + `shaders.dll`

- `shadercompiler.dll` first: SDL_shadercross behind `ShaderCompiler001`, stateless, with include callback, defines, reflection and errors.
- Sources move from `render/shaders/msl_source.cpp` to `assets/shaders/*.hlsl`.
- `shaders.dll`: names, variants, compile jobs through the compiler it was given, disk cache, `compileAll`.
- `render.dll` asks `IShaders` for bytecode and creates pipelines when it is ready (fallback until then). `ShaderLibrary` and the MSL file are deleted.
- Hot reload: changed file → recompile job → swap on the main thread; a failed compile keeps the old shader and reports the error.
- Tests: compile, error reporting with file and line, cache hit (no compile job on the second load), variant keys differ, hot reload swaps, reflection matches the source, **with no compiler module a cached shader loads and an uncached one fails cleanly**. None of these needs a display.

### Phase 3: the renderer split

One module at a time, each taken out of `render.dll` with the picture unchanged before the next begins (the existing window tests are the guard), then grown to its full interface.

- **3a. `materials.dll`:** move `MaterialDesc_t` handling out; templates, instances, parameter blocks, `prepare` with sort keys, pipeline cache, material files, fallback and error materials. Tests: parameters reach the shader (pixel read-back), instances of one template share a pipeline, a compiling shader gives the fallback, a failed one the error material, hot reload of a material file, stale handles ignored.
- **3b. `visibility.dll`:** first real culling the engine has (today everything submitted is drawn). BVH + grid, frustum / distance / layers, LOD, jobs, then software occlusion. Tests (no display): known boxes against known frustums, moving an object updates the result, layers filter, LOD picks by distance, occluded objects are dropped and nothing visible ever is, many views in one call, sphere / box queries, results identical with 1 and N workers.
- **3c. `lighting.dll`:** move sun, point lights and the shadow pass's maths out; light handles, clusters, shadow views + atlas, environment. Tests: cluster assignment against known lights (no display), shadow cascade matrices cover the view, atlas packing has no overlaps, light limit respected; with a display: a lit and a shadowed pixel.
- **3d. `postfx.dll`:** move bloom / tonemap / vignette out as the first effects; the stack, custom effects, volumes, then the remaining built-ins. Tests: an empty stack copies the image, each effect changes a known input the expected way (read-back), order matters and is respected, a custom effect runs, volume blending by position, targets follow a resize.
- **3e. `render.dll`:** what remains is the frame: views, pass order, sorting by the materials' keys, batching, instancing, skinning. No device code, no shader text, no overlay callback, no material / light / effect logic. Tests: the existing window tests, several views in one frame, render-to-texture, instanced draws counted as one batch.

### Phase 4: `draw2d.dll`

- Written new on `IGraphics`: batched textured triangle lists with scissor, transform, clip mask, texture cache, partial texture updates, an SDF shader.
- Tests: off-screen draws with pixel read-back (solid quad, textured quad, scissor cuts, draw order), batch counts in stats.

### Phase 4b: `text.dll`

- FreeType + HarfBuzz + SheenBidi behind `Text001`: fonts, families with fallback, shaping, layout, measuring, caret geometry, the growing glyph atlas (bitmap and SDF), rasterizing in jobs.
- `engine/core/font.*` and its unit test are deleted; world-space text in `render.dll` and the docs move to `IText`.
- Needs nothing from phases 1–4 (no GPU), so it can be built at any time before phases 5 and 8.
- Tests (no display): metrics of the fixture font, kerning and ligatures change advances, Turkish dotted / dotless i and combining marks shape correctly, fallback picks the second font for a missing glyph, wrapping / ellipsis / alignment against known numbers, caret index ↔ position round trips, right-to-left runs, the atlas grows and reports dirty rectangles, the same text shaped twice hits the cache.

### Phase 5: `gui.dll`

Written from scratch. Built in steps, each one usable and tested before the next:

- **5a. Core:** widget tree with handles, typed style properties and classes, Yoga layout, dirty tracking, draw-list output; panel, label, image. Text through `IText`.
- **5b. Input:** hit testing, capture, bubbling, focus, events out; button, toggle, checkbox, radio, slider, progress bar. Input arrives through the platform's event hook (the module never polls).
- **5c. Containers and text entry:** scroll view, virtualized list, grid, tabs, dropdown, modal, tooltip; text input with selection, clipboard and IME.
- **5d. Dynamics:** transitions and keyframes, data binding, layout files + style sheets loaded as jobs with hot reload, themes, localization hook.
- **5e. Navigation and polish:** gamepad / keyboard spatial navigation, drag and drop, several roots with priorities, world-space roots, the inspector panel.
- Code rules for this module (it is the largest piece of original code in the plan): data-oriented storage (widgets in flat arrays indexed by handle, no per-widget heap objects or virtual widget classes; a widget type is a table of functions), no allocation in a frame that changes nothing, every public call main-thread only, no exceptions across the interface, everything measurable through `stats()` (widgets, dirty layouts, draw commands, glyphs).
- Tests (most need no display: layout and events are pure data): layout results for each flex rule against known numbers, style class + state resolution and inheritance, dirty tracking (an unchanged frame does no layout and emits the same list), hit testing with overlap and clipping, event order (capture / bubble), focus and tab order, spatial navigation on a grid, each widget's behaviour driven by posted platform events, text wrapping / ellipsis / shaping of Turkish and combining characters, virtualized list creates only visible rows, binding updates, transitions reach their end value, a broken layout file fails cleanly and keeps the old tree, stale handles are ignored; with a display: pixel read-back of a small screen.

### Phase 6: `debugui.dll`

- ImGui context owned by the module; input through `imgui_impl_sdl3`, fed from `IPlatform::setEventHook`; render backend written against `draw2d`.
- Panel registry, layout persistence, the built-in panels.
- Delete `ui.dll`, `IUI`, `UI001` and the `imgui_impl_sdlgpu3` use.
- Tests: frame with no panels, a registered panel is called, input capture flags, the variables panel changes a variable (driven through posted events), running with the module absent.

### Phase 7: 2D data and math (`core.dll`, `assets.dll`)

- `CCamera2D`, tile math, 2D shape helpers in `core.dll` (`anim2d` is part of F5).
- `assets.dll`: image loading as jobs, atlas (Aseprite / TexturePacker JSON), tilemap (Tiled `.tmj` with external tilesets), animation clips from Aseprite tags. Fixtures under `assets/` (a small atlas, a small map).
- Tests (unit): camera world ↔ screen round trips, follow and bounds, animation timing and loop modes, frame events, tile ↔ world for each grid type. Tests (e2e): each loader on its fixture, bad files fail cleanly.

### Phase 8: `render2d.dll`

- Sprites, atlases, layers and sorting, cameras, text, debug shapes; then tilemaps (chunks, animated tiles, runtime edits), parallax, nine-slice; then pixel-perfect mode; then lights.
- 2D emitter mode in `particles.dll`.
- Tests: off-screen draws with pixel read-back (a sprite lands where the camera says, flip and pivot, layer and Y-sort order, tint and alpha), batch counts (1000 sprites of one atlas = one batch), only visible chunks drawn, pixel-perfect snapping.

### Phase 9: `physics2d.dll`

- Box2D behind the interface: bodies, shapes, step, queries, contact events, joints; the character mover; tilemap colliders.
- Tests (no display needed): a box falls and rests on ground, restitution bounces, layers filter, sensors report without pushing, ray and shape casts, the mover climbs a slope, stops at a wall and passes up through a one-way platform, tile colliders have no seams (a box slides across tile borders without catching), determinism of a fixed-step run.

### Phase 10: wrap-up

- Docs: `graphics.md`, `shaders.md` (library + compiler), `materials.md`, `lighting.md`, `visibility.md`, `postfx.md`, `text.md`, `draw2d.md`, `gui.md`, `debugui.md`, `2d.md` (render2d, camera, animation, tilemaps, physics2d); rewrite `rendering.md`; update `architecture.md`, `testing.md`, `CLAUDE.md` (layout line, "one renderer interface" rule becomes "one 3D and one 2D renderer interface", and in "Who owns SDL" the SDL_GPU owner becomes `graphics.dll` alone).
- Two sample host loops in the docs: a 3D game and a 2D game, showing which modules each loads and the wiring order.

## Order and size

Phase F comes first and stands alone: F1 → F2 are pure moves (small), F3 medium, F4 medium-large, F5 large, F6 medium, F7 small; F3–F6 are independent of each other.

Phases 1 → 2 → 3 are a chain; inside 3 the order is 3a → 3c → 3d → 3e, and 3b (no GPU) can be built at any time before 3e. Phase 4 needs 1 and 2. Phase 6 needs 4; phase 5 needs 4 and 4b; phase 8 needs 4, 4b and 3a, 3b, 3d (materials, visibility, post effects). Phases 3b, 4b, 7 and 9 need no GPU work at all (9 only needs 7 for tilemap colliders), so they can run alongside the graphics chain. Rough size: 1 medium, 2 large (the toolchain is the risk), 3 very large in total (3a large, 3b large, 3c large, 3d large, 3e medium), 4 medium, 4b medium-large, 5 very large (the biggest in the plan: a GUI library of our own; 5a + 5b alone are large), 6 medium (one backend + panels), 7 medium, 8 large, 9 medium-large.

If 2D games matter most, the shortest path to a playable 2D game is 1 → 2 → 3a → 3b → 3d → 4 → 4b → 7 → 8 → 9, with 3c, 3e, 5 and 6 after.

## Risks

- **Module borders on the hot path.** Materials, lighting, visibility and post effects are called every frame for every view. Mitigation: decision 11 (arrays across borders, never one call per object), a frame-time test scene measured before and after each of 3a–3e, and the rule that a step which makes the frame slower is fixed before the next one starts.
- **Wrong borders are expensive to move.** With no backward compatibility a border can be redrawn, but every user changes with it. Mitigation: each of 3a–3e first moves existing code out unchanged (the border is proven on working code) and only then grows.
- **The foundation move touches every file's includes.** F1 and F2 are done as moves with no other change, each in its own commit, so a mistake shows as a build error and nothing else. The local test game (`game/`) stops compiling until it is updated on request.
- **`core` growing back into a bag.** The pure / light / shared rule is checked at review: no file in `core` may include a third-party header other than glm.
- **Shader toolchain packaging** (DXC is large and awkward to build). Mitigation: phase 0 first; fall-back is offline compilation with the cache shipped, the runtime compiler being optional.
- **Threading inside `graphics`.** SDL_GPU allows resource creation off the main thread, but our module state is not thread-safe. Plan: jobs prepare data, the main thread makes the GPU calls, until measured otherwise.
- **Writing a GUI is the biggest job in this plan.** Text input (IME, selection, bidirectional text), scrolling and navigation are where home-made GUIs stay half-finished. Mitigation: libraries for layout and text shaping, the 5a–5e steps each shippable alone, and tests on pure data. Until 5b lands the engine has no player-facing UI except through ImGui.
- **Two UIs share input.** `wantsMouse / wantsKeyboard` on both `gui` and `debugui`, with a fixed priority (debug UI first), decided by the host.
- **Metal-only today.** Vulkan / D3D12 come for free only if the HLSL path is used everywhere; any backend-specific shader text left behind blocks that.
- **2D and 3D drifting apart.** Two renderers and two physics modules can grow two of everything. Rule: anything both need (textures, fonts, shaders, batching, cameras' maths helpers) lives below them, in `graphics`, `shaders`, `text`, `draw2d`, `assets` or `core`.
- **Pixel art.** Blurry or shimmering sprites come from sampling and sub-pixel positions, not from the renderer's features. Pixel-perfect mode and nearest sampling per atlas are in phase 8 from the start, with read-back tests.

## Out of scope

Render graph / frame graph, GPU-driven culling, a material editor, a GUI visual editor, a tile / sprite editor (Tiled and Aseprite are the editors), skeletal 2D animation (Spine-style; a later module if wanted), 2D navigation / pathfinding, replication of 2D state (the existing `replication.dll` already carries any fixed-size struct), the test game (`game/` is updated only when asked).

## Open questions for you

1. HLSL + SDL_shadercross as the shader path, or do you want Slang?
2. The GUI is our own (decided). Under it: Yoga for layout and FreeType + HarfBuzz for text (my choice), or do you want layout and text shaping written by us too? And the layout-file format: JSON (my choice, a parser exists) or a small format of our own?
3. Module names: `graphics`, `shaders`, `shadercompiler`, `text`, `materials`, `lighting`, `visibility`, `postfx`, `render`, `draw2d`, `gui`, `debugui`, `render2d`, `physics2d`. Change any?
4. Should a release build be able to ship without `debugui.dll` entirely (my assumption: yes)?
5. Box2D for 2D physics (my choice), or another library?
6. After phase F, which comes first for you: the 2D path (1 → 2 → 3a → 3b → 3d → 4 → 4b → 7 → 8 → 9) or the 3D / UI path (1 → 2 → 3 → 4 → 4b → 5 → 6)?
7. Do you want skeletal 2D animation (Spine-like) in this plan, or is frame animation enough for now (my assumption: enough)?
8. Foundation names: `core`, `engine`, `compression`, `files`, `animation`, `world`. Change any? And is Brotli wanted next to zstd, LZ4, gzip and zlib (my assumption: yes)?
