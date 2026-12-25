# zigzag

A reusable **game engine**: many independent shared libraries (DLLs), each behind a versioned interface. The repo contains the engine, its tests and its docs, nothing else. No game rules, no executables that are a game.

**Details live in `docs/`** (start at `docs/README.md`): architecture, building, testing, platform, rendering, networking, physics, animation, gameplay helpers, logging, conventions. Read the page for the area you touch, and update it in the same change.

An **example game** sits in `./example-game` (its own `CLAUDE.md` and `xmake.lua`). It exists to try the engine by hand and to show how a game uses it; the engine never depends on it. **Do not edit `example-game/` unless asked**: engine API changes may leave it not compiling until the user asks for it to be updated.

## Working rules

- **Keep code simple.** Short functions, no clever abstractions. When code gets complex, simplify it.
- **Use ready-made libraries** (glm, EnTT, Jolt, Box2D, miniaudio, Assimp, SDL3, spdlog, Dear ImGui, libsodium, zstd, LZ4, zlib, Brotli, glslang, SPIRV-Cross, FreeType, HarfBuzz, SheenBidi, Yoga, nlohmann_json, GoogleTest) instead of writing our own; extend them only when needed. Exception: the player-facing GUI is our own (`gui.dll`, `docs/gui.md`).
- **`core.dll` stays pure.** Only shared types and math go into `src/engine/core`: no state, no files, no threads, no third-party library except glm. Anything else is a module.
- **Never write cryptography.** Encryption, hashing of secrets and key handling go through `crypto.dll` / `secrets.dll` (libsodium).
- **Nothing blocks the main thread, and no module starts its own thread.** Slow work (lookups, file loading, compiling) runs through `threads.dll` (`threading::run` / `runThen`); locks come from there too.
- **Files go through `files.dll`** (`files::find` / `read`): no module searches the disk for assets itself. **Compression goes through `compression.dll`.**
- **Fix wrong/buggy old code instead of building on it.**
- **Prefer namespaced free functions over classes.** A class only when it holds state or implements an interface.
- File edits: use the built-in Read/Edit/Write tools, not sed/python replacement scripts.
- **NO backward compatibility. Ever.** When an API changes, change it, delete the old one, and update every engine caller and test in the same change. No `Foo002 : Foo`, shims, deprecated wrappers or aliases.
- **Interface versions are never bumped unless the user explicitly asks.** Every interface is at `001`.
- **Everything in the engine is a shared library** behind an interface. Three exceptions: `interface` (static: the CreateInterface registry must be local to each module), `core` (shared, but linked and without an interface: plain types and math) and `host` (static, optional, linked by executables only: starts the services, loads modules, wires the drawing modules and the session transports; `docs/host.md`). The engine has no executables except its tests and the command line tools under `tools/` (hosts like any other; output with `std::println`). **Modules never link each other** (only `core`).
- **`engine.dll` is the runtime** (`EngineFactory001` → `IEngineToServer`, `IEngineToClient`): everything a game's client and server send each other goes through it. A process may be server, client or both (loopback networks, `docs/networking.md`).
- **The engine never includes game code** and knows no game rules. When a decision is the user's (which clip plays, what a button does), the engine exposes data and math and leaves the decision out.
- **Identity and authentication are the game's.** The engine carries opaque bytes and waits for the game's `accept` / `reject`; it never decides who a player is (no passwords, names or accounts in engine code).
- **Settings are variables** (`IVars`): a module defines its tunables on the `IVars` it is given instead of hard-coding them.
- **One 3D and one 2D renderer interface:** `IRenderer` (`Renderer001`) and `IRenderer2D` (`Renderer2D001`). They own the frame order only: the look is `materials.dll`, light is `lighting.dll`, the finished image is `postfx.dll`, culling is `visibility.dll`, shaders are HLSL files under `assets/shaders` through `shaders.dll`, text is `text.dll`, flat triangles are `draw2d.dll` ("Who draws what" in `docs/architecture.md`).
- **Each part of SDL has one owner.** Window, event loop and input state: `platform.dll` only; nobody else polls events or asks SDL for input, everything goes through `IPlatform`. SDL_GPU: `graphics.dll` only; every other module draws through `IGraphics`. A module that wraps a library may use that library's official SDL backend inside itself, fed from the platform's event hook. No SDL type appears in an interface (opaque pointers only). Details: `docs/architecture.md`.
- **Every change comes with tests.** New pure function → a unit test (`src/tests/unit/`); new or changed module behaviour → an e2e test (`src/tests/e2e/`). Tests needing a display or sound device `GTEST_SKIP()` without one.
- More files means longer compile times: add an `hpp`/`cpp` pair only when it is really needed.
- Moving files: move first (`git mv`), then fix includes, then write code. Do not mix a move with behaviour changes.
- Documentation goes under `docs/`; this file stays short (general info and rules only).

## Layout

Include root is `src/`.

```
xmake.lua            engine targets + unit_tests + e2e_tests; includes example-game/ only if the folder exists
src/engine/          interface/ (static lib: registry + all i_*.hpp), core/ (core.dll: linked; shared types and math),
                     host/ (static lib for executables: services, module loading, wiring),
                     engine/ (engine.dll: the runtime, both ends of a session),
                     log/ threads/ files/ platform/ particles/ assets/ audio/ physics/ physics2d/ network/ vars/
                     replication/ crypto/ secrets/ compression/ animation/ world/ map/ visibility/
                     graphics/ shadercompiler/ shaders/ materials/ lighting/ postfx/ render/ render2d/ draw2d/ text/
                     gui/ debugui/ profiler/ (one DLL each)
src/tests/           unit/ (no module loaded), e2e/ (loads the real DLLs through their interfaces)
tools/               pack/ (zigzag_pack: folders -> one pack file, `docs/files.md`)
xmake/               modules.lua (table of modules: options, packages, presets), rules/ (what games apply: game, module),
                     tasks/ + scripts/ (`xmake sdk`)
packages/ sdk/       the xmake package recipe; CMake / MSBuild / pkg-config files of the SDK archive (`docs/sdk.md`)
assets/              engine shaders (shaders/*.hlsl), fonts, and test fixtures (models/, 2d/, materials/, gui/)
docs/                documentation
```

Cross-module `#include`s are limited to `engine/interface/` and `engine/core/` headers. To add a module, follow "Adding a module" in `docs/architecture.md`.

## Language and naming (full table: `docs/conventions.md`)

- **C++26.** Forbidden: `NULL`, `new`/`delete` (unless a library demands it, with a comment), C arrays, `printf`, `typedef`, `using namespace` in headers, `Manager` in names. Log with `ZIGZAG_LOG_*("category", "fmt {}", ...)`, never `std::cout`/`std::cerr`.
- Namespace `zigzag` (+ sub-namespace per function group), macros `ZIGZAG_*`, export macros `<MODULE>_API`.
- Files `snake_case`; classes `CName`; interfaces `IName` + `kNameInterface`; data structs `Name_t`; enums `EName` with `kValue`; members `m_name`; functions `camelCase`; constants `kName`.

## Build

```
xmake f -m debug               # or -m release
xmake build unit_tests e2e_tests   # engine + tests only (skips ./example-game)
xmake test                     # unit_tests + e2e_tests
xmake run e2e_tests --gtest_filter=Physics.*
```

Output: `out/<plat>-<arch>-<mode>/{engine,tools,tests,logs}`. Assimp comes from Homebrew (`brew install assimp`).

## Commits

Only when asked. Short messages that say what changed, starting with a type (`feat:`, `fix:`, `docs:`, `ci:`, ...): release-please makes the version and the changelog from them (`docs/releasing.md`).
