# Architecture

zigzag is a set of shared libraries. Each one does one job and is reached through a versioned interface. A program that uses the engine (a "host") loads the modules it wants and asks each for its interface by name. Modules never link each other.

## Source layout

Include root is `src/`: `#include "engine/render/frame/render_system.hpp"`, `#include "engine/interface/i_physics.hpp"`.

```
xmake.lua            engine targets + unit_tests + e2e_tests
src/
  engine/            ENGINE ROOT
    interface/       `interface` static lib: CreateInterface registry, CModule loader, every engine interface (i_*.hpp),
                     render_types.hpp, network_task.hpp
    core/            core.dll, linked: shared types and math (mesh types, tick constants, camera, ray, primitives,
                     launch options, animation data types, 2D data and math, process exit)
    host/            `host` static lib for executables: services, modules by name, wiring (host.md)
    engine/          engine.dll: the runtime (EngineFactory001: IEngineToServer, IEngineToClient)
    log/ threads/ files/ platform/ particles/ assets/ audio/ physics/ physics2d/ network/ vars/ replication/
    crypto/ secrets/ compression/ animation/ world/ map/ visibility/
    graphics/ shadercompiler/ shaders/ materials/ lighting/ postfx/ render/ render2d/ draw2d/ text/ gui/ debugui/
    profiler/
                     each one its own DLL behind an interface
  tests/
    unit/            no module loaded: core.dll + interface code
    e2e/             loads the real DLLs and uses them through interfaces
tools/               command line programs for building games: pack/ (zigzag_pack, files.md)
xmake/               modules.lua (the table of modules), rules/ (build rules for games), tasks/ and scripts/ (`xmake sdk`)
packages/            the xmake package recipe: this repository is a package repository (sdk.md)
sdk/                 CMake, pkg-config and MSBuild files and license texts of the SDK archive (sdk.md)
assets/              engine files: shaders/ (HLSL), fonts/, and test fixtures (models/, 2d/, materials/, gui/)
docs/                this documentation
```

- `src/engine` is the root of the whole engine. Every module has the same shape: `src/engine/<module>/{api.hpp,module.cpp,...}`.
- **`core` and `engine` are different things.** `core.dll` is a toolbox: pure types and math that modules and hosts link. It holds no state and does nothing on its own. `engine.dll` is the runtime a game talks to: joining, inputs, snapshots, messages, everything a client and a server send each other.
- **What may go into `core`:** only code that is pure (no state, no files, no threads), light (no third-party library except glm) and shared (at least two modules use it). Everything else is a module: every module links `core`, so whatever is added to it is paid by all of them, the dedicated server included.
- Direct `#include`s across engine modules are limited to `engine/interface/` and `engine/core/` headers.
- Dependency direction: `engine/interface` ← all modules. `engine/core` ← `assets`, `animation`, tests, users.
- An example game sits in `./example-game`. The root build picks it up only if the folder exists, and nothing in the engine depends on it.

## Modules

On Windows a module is `engine.dll`; on macOS `libengine.dylib`; on Linux and Android `libengine.so`. `moduleFileName()` follows the same rule.

| Target | Kind | Interface | Contents |
| --- | --- | --- | --- |
| `interface` | **static lib** | | CreateInterface registry, `queryInterface<T>`, `CModule` (dlopen / LoadLibrary), all interface definitions, `net::Task` coroutine helpers |
| `core` | shared, **linked** | (headers) | Plain shared types and math used by everything. No interface |
| `host` | **static lib**, linked by executables | (headers) | `CHost`, `mountGameFiles`, `createSessionNetworks`, `startDrawing`. Optional. See [host.md](host.md) |
| `engine` | shared | `EngineFactory001` | The runtime: the server and client ends of a session (`IEngineToServer`, `IEngineToClient`), as many as a process needs. See [session.md](session.md) |
| `files` | shared | `Files001` | Virtual file system: mounts, reading, writing, watching. Bound to every module. See [files.md](files.md) |
| `compression` | shared | `Compression001` | zstd, LZ4, gzip, zlib, Brotli. See [compression.md](compression.md) |
| `animation` | shared | `Animation001` | Sampling, blending, animators, graphs, root motion, IK, 2D frame clips. See [animation.md](animation.md) |
| `world` | shared | `WorldFactory001` | Entities, transform hierarchy, pawn / controller. See [world.md](world.md) |
| `map` | shared | `Map001` | Maps as data: entities, properties, chunks, JSON and binary files. Optional. See [map.md](map.md) |
| `visibility` | shared | `VisibilityFactory001` | Culling and spatial queries, no GPU. See [visibility.md](visibility.md) |
| `log` | shared | `Log001` | spdlog: async, rotating file + colored console. See [logging.md](logging.md) |
| `platform` | shared | `Platform001` | SDL3: window, displays, events, input devices, clipboard, system. See [platform.md](platform.md) |
| `graphics` | shared | `Graphics001` | The only GPU owner (SDL_GPU): device, swapchain, textures, buffers, pipelines, passes, read-back. See [graphics.md](graphics.md) |
| `shadercompiler` | shared | `ShaderCompiler001` | HLSL → SPIR-V and MSL, with reflection (glslang + SPIRV-Cross). A shipped game with a full shader cache can leave it out. See [shaders.md](shaders.md) |
| `shaders` | shared | `Shaders001` | Shader files, variants, compiling on jobs, the disk cache, hot reload. See [shaders.md](shaders.md) |
| `materials` | shared | `Materials001` | What a surface looks like: templates, instances, material files, pipelines per pass. See [materials.md](materials.md) |
| `lighting` | shared | `Lighting001` | Lights, clustered culling, shadow views and the shadow atlas, the light data shaders read. See [lighting.md](lighting.md) |
| `postfx` | shared | `PostFx001` | How the image is finished: effect stacks per camera, volumes, custom effects. See [postfx.md](postfx.md) |
| `render` | shared | `Renderer001` | The 3D frame: meshes, views, pass order, sorting, batching, world-space text. See [rendering.md](rendering.md) |
| `render2d` | shared | `Renderer2D001` | The 2D frame: sprites, tilemaps, 2D text and lights, layers. See [2d.md](2d.md) |
| `draw2d` | shared | `Draw2D001` | The one low-level 2D drawer: triangle lists with textures, scissor, rounded masks. See [draw2d.md](draw2d.md) |
| `text` | shared | `Text001` | Fonts, shaping, bidirectional text, layout, the glyph atlas (FreeType, HarfBuzz, SheenBidi). See [text.md](text.md) |
| `gui` | shared | `Gui001` | Our own retained GUI for players: widgets, styles, layout (Yoga), input, animation, data binding. See [gui.md](gui.md) |
| `debugui` | shared | `DebugUI001` | Dear ImGui for developer tools, drawn through `draw2d`. See [debugui.md](debugui.md) |
| `profiler` | shared | `Profiler001` | CPU scopes, counters, frame times, captures for Perfetto, a debug UI panel. Optional; bound to every module. See [profiler.md](profiler.md) |
| `assets` | shared | `Assets001` | Models (Assimp), images, atlases, tilemaps + cache. See [animation.md](animation.md), [2d.md](2d.md) |
| `particles` | shared | `Particles001` | CPU particle simulation, 3D and 2D. See [gameplay.md](gameplay.md), [2d.md](2d.md) |
| `audio` | shared | `Audio001` | miniaudio. See [gameplay.md](gameplay.md) |
| `physics` | shared | `PhysicsFactory001` | Jolt. See [physics.md](physics.md) |
| `physics2d` | shared | `Physics2DFactory001` | Box2D: bodies, joints, queries, a character mover, tile colliders. See [physics2d.md](physics2d.md) |
| `network` | shared | `NetworkFactory001` | TCP + UDP on one port. See [networking.md](networking.md) |
| `threads` | shared | `Threads001` | The shared worker pool, main-thread queue and locks. See [threads.md](threads.md) |
| `crypto` | shared | `Crypto001` | Key exchange, authenticated encryption, signatures (libsodium). See [security.md](security.md) |
| `secrets` | shared | `SecretsFactory001` | Credentials and secrets encrypted at rest. See [security.md](security.md) |
| `vars` | shared | `VarsFactory001` | Typed settings, console commands, profiles. See [vars.md](vars.md) |
| `replication` | shared | `ReplicationFactory001` | Snapshots, delta, clock, interpolation, prediction. See [session.md](session.md) |

`interface` is static because the registry it holds must exist once **per module**, so it is compiled into each one. `host` is static because it binds the shared services to the executable that links it; no module links it. `core.dll` is the only shared library that is linked instead of loaded, and it has no interface on purpose.

## Interface system (Source-style CreateInterface)

- Every module exports **one** C function: `void* CreateInterface(const char* name, int* returnCode)`. `ZIGZAG_EXPORT_MODULE()` generates it (and `BindLog`, `BindThreads`, `BindFiles`: the three services every module is handed when it is loaded, see [logging.md](logging.md), [threads.md](threads.md), [files.md](files.md); and `BindProfiler` for the optional [profiler](profiler.md)); it is used once, in the module's `module.cpp`.
- Classes register themselves in the module-local registry with `ZIGZAG_EXPOSE_INTERFACE(ImplClass, InterfaceType, kVersionName)`. The instance is a function-local `static`: one object for the lifetime of the module, no ownership transfer.
- Interface names carry a version and every one is at `001`. An interface is changed in place and all callers are fixed; a second version is never added next to the first.
- **Factories:** where one process needs several instances (a client and a server each need their own physics world and network connection), the module exposes a factory: `IPhysicsFactory::createWorld`, `INetworkFactory::createNetwork`. The factory owns what it creates until the module exits, or until `destroyWorld` where there is one.
- Interface pointers travel as `void*`; `queryInterface<T>` does the `static_cast` in one place.
- Loaded modules stay open until the process ends (no `dlclose`).
- A module cannot look up another module (its registry is its own). When one needs another (`engine` needs `network`, `vars`, `replication`), the host passes the interface pointers in a description struct.

## Who owns SDL

SDL is several libraries in one, so the rule is per part, not "one module only":

| Part of SDL | Owner | Everyone else |
| --- | --- | --- |
| Window, event loop, input state, clipboard, displays | `platform.dll` | Goes through `IPlatform`. Never calls `SDL_PollEvent` or asks SDL for input: there is one event queue, and a second reader would eat the first one's events. |
| SDL_GPU (device, swapchain, GPU resources) | `graphics.dll`, alone | Goes through `IGraphics` with plain handles. (`graphics` also starts SDL's video subsystem for itself, which SDL counts, so an off-screen device works without a window.) Every module that draws (`render`, `render2d`, `draw2d`, `materials`, `lighting`, `postfx`) includes no SDL header |

- **Official backends are allowed.** A module that wraps a library (Dear ImGui in `debugui.dll`) may use that library's maintained SDL input backend inside itself instead of rewriting it. It gets its events from the platform's hook (`IPlatform::setEventHook`); it does not poll. Its drawing still goes through `draw2d`.
- **No SDL type in an interface.** Windows, devices and events cross module borders as opaque pointers, so engine users never need SDL headers.
- Tests may include SDL to post fake input (`platform_test.cpp`).

Why: one event queue has one reader, platform differences stay in one module, and input can be faked from one place in tests. Why not stricter: forcing every SDL call into `platform.dll` would make it own the GPU too, and banning official backends means rewriting tested code (IME, key maps, gamepads, cursors) for no gain.

## Who draws what

Nothing but `graphics.dll` touches the GPU, and each question about a picture has one owner:

| Question | Owner |
| --- | --- |
| How do bytes reach the GPU? | `graphics` |
| Where do shaders come from? | `shadercompiler` (compiles), `shaders` (files, variants, cache, hot reload) |
| What does a surface look like? | `materials` |
| What light arrives, and what is in shadow? | `lighting` |
| What can be skipped? | `visibility` |
| How is the image finished? | `postfx` |
| In what order is a 3D frame drawn? | `render` |
| In what order is a 2D frame drawn? | `render2d` |
| How do 2D triangles get drawn? | `draw2d` (used by `render2d`, `gui`, `debugui`) |
| Which glyphs, and where? | `text` (used by `gui`, `render2d`, `render`) |

A host wires them in dependency order, handing each one the interfaces it needs (modules cannot look each other up):

```
platform (window) → graphics → shadercompiler → shaders → materials, lighting, postfx, text, draw2d
                  → render (3D) and / or render2d (2D) → gui, debugui
```

Shut down in the reverse order. Every frame: `platform->pollEvents()`, `files->pump()`, `threads->pumpMain()`, `shaders->pump()`, then the game, then `graphics->beginFrame()` → the 3D renderer → the 2D renderer → `gui->draw()` → `debugui` → `graphics->endFrame()`. A module that is not loaded is simply left out of the description structs: a 2D game loads no `render`, `lighting` or `physics`; a dedicated server loads none of this section.

## What a host does

The `host` library does all of this in a few calls ([host.md](host.md)). By hand it is:

```cpp
zigzag::CModule logModule;
zigzag::ILog* log = zigzag::startLogging(logModule, engineDir, logConfig);  // log first
zigzag::bindCoreLog(log);                                                   // core.dll is linked, not loaded

zigzag::CModule threadsModule, filesModule;                                 // then the two other shared services
zigzag::IThreads* threads = zigzag::startThreads(threadsModule, engineDir);
zigzag::IFiles* files = zigzag::startFiles(filesModule, engineDir);
zigzag::bindCoreFiles(files);

zigzag::CModule platformModule;
platformModule.load(engineDir / zigzag::moduleFileName("platform"));
zigzag::registerModuleFactory(platformModule.factory());
// ... more modules ...

auto* platform = zigzag::queryInterface<zigzag::IPlatform>(&zigzag::resolveInterface, zigzag::kPlatformInterface);

// ... run ...
zigzag::exitProcess(log, 0);
```

`src/tests/e2e/main.cpp` is a complete, small host built on the library.

## Adding a module

1. `src/engine/<name>/{api.hpp,module.cpp,...}` with the implementation class.
2. The interface in `src/engine/interface/i_<name>.hpp`.
3. A row in `xmake/modules.lua` (its libraries, the modules it needs) and, when a preset should have it, its name there; its name in the module list of `packages/z/zigzag-engine/xmake.lua`. The option, the target and the SDK follow from the row.
4. A row in `src/tests/e2e/modules_test.cpp` and its own `src/tests/e2e/<name>_test.cpp`.
5. A page (or a section) under `docs/`.

## Output layout

`out/<plat>-<arch>-<mode>/engine/` holds the engine DLLs, `out/.../tools/` the command line tools, `out/.../tests/` the test executables, `out/.../logs/` log files. Everything outside `engine/` finds the engine through an rpath of `../engine`. Intermediate files stay in xmake's `build/`.
