# zigzag documentation

| Page | What it covers |
| --- | --- |
| [architecture.md](architecture.md) | Source layout, the modules, the CreateInterface system, how a host loads the engine |
| [host.md](host.md) | The `host` library: start the engine, mount the game's files, offline / listen / client / dedicated sessions, wiring of the drawing modules |
| [building.md](building.md) | Toolchain, libraries, build commands, output folders, shipping a game, platform status |
| [sdk.md](sdk.md) | Using the engine in a project: xmake package and rules, choosing modules, the SDK archives, CMake, MSBuild, pkg-config |
| [releasing.md](releasing.md) | Versions, changelog, release candidates, what CI checks |
| [testing.md](testing.md) | Unit and end-to-end tests: where they live, how to run and write them |
| [platform.md](platform.md) | `platform.dll`: window, displays, events, keyboard, mouse, gamepads, touch, sensors, clipboard, system, dialogs |
| [graphics.md](graphics.md) | `graphics.dll`: the only GPU owner (device, textures, buffers, pipelines, passes, read-back) |
| [shaders.md](shaders.md) | `shadercompiler.dll` and `shaders.dll`: HLSL, binding conventions, variants, cache, hot reload |
| [materials.md](materials.md) | `materials.dll`: templates, instances, material files, the slot convention |
| [lighting.md](lighting.md) | `lighting.dll`: lights, clusters, shadows, `lighting.hlsli` |
| [postfx.md](postfx.md) | `postfx.dll`: effect stacks, volumes, custom effects |
| [rendering.md](rendering.md) | `render.dll`: the 3D frame, views, batching, world-space text |
| [2d.md](2d.md) | 2D: camera and math in `core`, atlases and tilemaps in `assets`, `render2d.dll`, 2D particles |
| [draw2d.md](draw2d.md) | `draw2d.dll`: the low-level 2D drawer under the GUI, the debug UI and the 2D renderer |
| [text.md](text.md) | `text.dll`: fonts, shaping, layout, carets, the glyph atlas |
| [gui.md](gui.md) | `gui.dll`: the retained player-facing GUI |
| [debugui.md](debugui.md) | `debugui.dll`: Dear ImGui for developer tools |
| [profiler.md](profiler.md) | `profiler.dll`: CPU scopes, counters, frame times, Perfetto captures, the profiler panel |
| [physics2d.md](physics2d.md) | `physics2d.dll`: Box2D bodies, joints, queries, character mover, tile colliders |
| [networking.md](networking.md) | `network.dll`: TCP + UDP on one port, handshake, events, coroutines |
| [session.md](session.md) | `engine.dll` (`EngineFactory001`: server and client ends) and `replication.dll`: built-in / listen / dedicated server, joining, snapshots, delta, interpolation, prediction |
| [files.md](files.md) | `files.dll`: mounts, reading, writing, file watching, pack files and the `zigzag_pack` tool |
| [compression.md](compression.md) | `compression.dll`: zstd, LZ4, gzip, zlib, Brotli |
| [world.md](world.md) | `world.dll`: entities, transform hierarchy, pawn / controller |
| [map.md](map.md) | `map.dll`: maps as data (entities, properties, chunks), JSON and binary files, validation, spawning |
| [visibility.md](visibility.md) | `visibility.dll`: culling and spatial queries |
| [threads.md](threads.md) | `threads.dll`: the shared worker pool, main-thread queue, named threads, locks |
| [security.md](security.md) | `crypto.dll`, `secrets.dll`, encrypted connections |
| [vars.md](vars.md) | `vars.dll`: typed variables, layers, console commands, profiles, config files |
| [physics.md](physics.md) | `physics.dll`: rigid bodies, characters, queries, events, state for rollback (all in bulk) |
| [animation.md](animation.md) | `animation.dll`: skinned models, clips, animators, graphs, IK, 2D frame clips |
| [gameplay.md](gameplay.md) | Engine-level helpers a game builds on: launch options, primitive meshes, particles, audio |
| [logging.md](logging.md) | `log.dll`, the log macros, levels, process exit |
| [conventions.md](conventions.md) | Language rules and the naming table |

Rules for working in this repository are in [../CLAUDE.md](../CLAUDE.md); how to contribute is in [../CONTRIBUTING.md](../CONTRIBUTING.md).
