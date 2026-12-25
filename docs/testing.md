# Testing

Tests are the engine's proof that it works. They use GoogleTest and live in `src/tests/`.

```
xmake test                                      # both suites
xmake run unit_tests
xmake run e2e_tests
xmake run e2e_tests --gtest_filter=Physics.*    # one suite
```

Tests run with the repository root as the working directory, so `assets/` is found.

## Unit tests (`src/tests/unit/`)

Plain engine code with no module loaded: math, parsing, data, the registry. The executable links `core` and `interface` and uses GoogleTest's `main`. One file per subject:

| File | Subject |
| --- | --- |
| `camera_test.cpp` | `CCamera`, `clampViewAngles`, depth range |
| `ray_test.cpp` | `raySphere`, `rayCapsule` |
| `launch_options_test.cpp` | `parseLaunchOptions`, log level names, tick rate range |
| `camera2d_test.cpp`, `math2d_test.cpp` | `CCamera2D`, rectangles, tile math (orthogonal, isometric, hex) |
| `primitives_test.cpp` | box and plane meshes, `files::find` with no module loaded |
| `interface_test.cpp` | `ZIGZAG_EXPOSE_INTERFACE`, `queryInterface`, `resolveInterface`, `CModule` |
| `network_task_test.cpp` | `net::Task` / `net::nextEvent` with a fake `INetwork` |
| `gpu_shader_test.cpp` | `shaderTargetOf`, `makeGpuShader` with a fake device |
| `profiler_test.cpp`, `profiler_off_test.cpp` | the `ZIGZAG_PROFILE_*` macros: no profiler, not recording, compiled out |
| `wire_test.cpp` | `wire::put`, `wire::CReader` (packet bytes) |

## End-to-end tests (`src/tests/e2e/`)

These load the **real DLLs** from `out/.../engine` and use them only through their interfaces, exactly like a host.

- `main.cpp` is the host: a `CHost` ([host.md](host.md)) starts log, threads, files and the profiler; it runs the tests and ends with `CHost::exit`.
- `modules.hpp`: `e2e::module(name)` loads a module once; `e2e::interfaceOf<T>(module, interfaceName)` returns its interface.

| File | Suites | What is exercised |
| --- | --- | --- |
| `modules_test.cpp` | `Modules` | Every module loads, exposes its interface, refuses other names, is found by `resolveInterface` |
| `host_test.cpp` | `Host`, `HostSession`, `HostDrawing` | Services and module loading; a player joining offline, on a listen server, as a client and on a dedicated server; drawing modules started, partly started, refused and restarted |
| `log_test.cpp` | `Log` | Levels, category overrides, messages reaching the file |
| `network_test.cpp` | `Network` | A server and a client over 127.0.0.1: handshake, reliable, unreliable, broadcast, size limit, fake lag / loss, disconnect. `Loopback`: the same without sockets (events, limits, fake lag / loss, last words), and a combined network serving a local and a remote peer |
| `threads_test.cpp` | `Threads`, `NonBlockingConnect` | Jobs, waiting, priorities, parallel loops, main-thread queue, named threads, locks, global mutexes; connecting without blocking |
| `crypto_test.cpp` | `Crypto`, `SecureNetwork`, `Secrets` | Key exchange, sealing, signatures; encrypted connections and server identity; vaults (wrong password, tampering, key protection) |
| `files_test.cpp` | `Files` | Mount priority, refused paths, atomic writes, listing, async reads, file watching, packs |
| `pack_test.cpp` | `Pack` | The `zigzag_pack` program: round trip, same input = same bytes, errors and exit codes, damaged packs; `mountGameFiles`: which pack overrides which; shaders, fonts, materials and models read from a pack only |
| `compression_test.cpp` | `Compression` | Every codec: round trips, corrupt input, output limit, format detection, streams, dictionaries |
| `animation_test.cpp` | `Animation` | Pose math on a hand-built model, animators, layers and masks, graphs, root motion, events, IK, 2D frame clips |
| `world_test.cpp` | `World` | Entities and stale handles, hierarchy, names and tags, pawn / controller (possess, take over, view target), events |
| `map_test.cpp` | `Map` | Ids, class queries, properties, round trips in both formats, damaged files, validation, files and async loading, spawning |
| `visibility_test.cpp` | `Visibility` | Frustum, distance, layers, LOD, occlusion, queries, compared against brute force |
| `vars_test.cpp` | `Vars` | Types, ranges, layers, commit, callbacks, flags, console, profiles, files, launch arguments, replication |
| `replication_test.cpp` | `Replication`, `Prediction` | Delta, lost packets, removal, relevance, send interval, budget, interpolation, extrapolation, clock; predict / reconcile |
| `session_test.cpp` | `Session` | `engine.dll`: a server end and a client end over 127.0.0.1 (`LocalSession`: on loopback, with fake lag and resume; `ListenSession`: host on loopback plus a remote player): joining decided by the game, messages, console, state, inputs, replicated variables, kick, broken connections (suspend / resume, reliable traffic kept, timeouts, giving up) |
| `physics_test.cpp` | `Physics` | Bodies, layers, sensors, contacts, characters (walking, walls, crouching), rays, bulk calls, saved and restored state, server and client worlds |
| `assets_test.cpp` | `Assets` | `models/robot.glb`: mesh, skeleton, clips, cache, posing |
| `particles_test.cpp` | `Particles` | Emit, update, lifetime, clear |
| `platform_test.cpp` | `System`, `Desktop`, `PlatformWindow` | System information, displays, clipboard, a real window, and input |
| `window_test.cpp` | renderer suites | The 3D renderer on the real modules (graphics, shaders, materials, lighting, postfx, visibility, text): views, render-to-texture, instancing, culling, LOD meshes, lit and shadowed pixels, transparency, skinning, world-space text, post stacks, debug lines |
| `graphics_test.cpp` | `Graphics` | The GPU device: textures, buffers, pipelines, passes, scissor, blending, read-back, stale handles |
| `compute_test.cpp` | `Compute` | Compute passes, 3D textures, storage writes: exact values read back, every misuse and its error |
| `shaders_test.cpp` | `Shaders` | HLSL → SPIR-V / MSL, reflection, errors with file and line, includes, variants, the cache, hot reload |
| `materials_test.cpp` | `Materials` | Templates, instances, parameters, material files, fallback and error materials, hot reload |
| `lighting_test.cpp` | `Lighting` | Light selection and priority, clusters, cascades, the shadow atlas, a lit and a shadowed pixel |
| `postfx_test.cpp` | `PostFx` | Stacks, volumes and blending, every built-in effect on known pixels, a custom effect |
| `draw2d_test.cpp` | `Draw2D` | Triangles, textures, modes, blending, scissor, rounded masks, merging of commands |
| `render2d_test.cpp` | `Render2D` | Sprites, sorting, batching, culling, tilemaps, cameras, pixel-perfect mode, text, lights, post stacks |
| `text_test.cpp` | `Text` | Metrics, kerning, ligatures, fallback, wrapping, alignment, carets, right-to-left, the atlas, SDF |
| `gui_test.cpp`, `gui_files_test.cpp` | `Gui` | Tree, styles, layout, input routing, every widget, drawing into a recording drawer; animation, binding, screen files, navigation, drag and drop |
| `debugui_test.cpp` | `DebugUI` | Panels, input capture, drawing through draw2d |
| `profiler_test.cpp` | `Profiler` | Scope trees, worker threads, counters, the frame ring and its statistics, pausing, overflow, the Chrome trace, captures, variables |
| `physics2d_test.cpp` | `Physics2D` | Bodies, shapes, joints, queries, events, the character mover, one-way platforms, tile colliders |
| `assets2d_test.cpp` | `Assets2D` | Images, Aseprite / TexturePacker atlases, Tiled maps, broken files, async loading |
| `audio_test.cpp` | `Audio` | A sound file played from its bytes, missing and broken files, shutdown during a read |

**Pictures are checked by reading pixels back.** GPU tests draw into an off-screen texture and read it (`IGraphics::readTexture`), so they compare real pixels at known places; they need a GPU but no visible window.

**Nothing appears on the screen:** `e2e_tests` runs as a background process (`stayInBackground()` in `main.cpp`): no Dock icon, no focus taken. A test creates its window with `.hidden = true`; one that must show it sets the opacity to 0 first.

**Input without hands:** `platform_test.cpp` posts SDL events (key, mouse, wheel, text, finger, drop, window and app events) into the queue `platform.dll` reads. It is the only test that includes SDL.

**No display, no sound device:** tests that need one call `GTEST_SKIP()`. They show as skipped, never as failed.

**Not covered:** whether a whole picture looks right. Tests read single pixels at known places; nothing compares full images, so the overall look is checked by eye.

## Writing a test

- No module needed → a unit test. Touches a module's interface, or more than one module → an end-to-end test.
- A new module gets a row in `modules_test.cpp` and its own file.
- Use `TEST_F` with a fixture when there is shared setup. Name tests after the behaviour: `CharacterFallsAndLandsOnTheGround`, not `Test1`.
- `using namespace zigzag;` inside the file's anonymous namespace.
- Fixtures are in the root `assets/`: `fonts/DejaVuSans.ttf`, `models/robot.glb` (11 joints, clips `idle` 2.0 s and `wave` 1.6 s), `2d/` (atlases and Tiled maps), and `test_*` files under `shaders/`, `materials/` and `gui/`.
- A GPU test starts an off-screen device (`graphics->initialize({})`), pumps `shaders->pump()` until its shaders are ready (with a timeout), and skips when there is no GPU.
