# The host library (`host`, static)

`src/engine/host/`. What every executable that uses the engine does the same way. It is optional: everything here can be done by hand with `module_loader.hpp` ([architecture.md](architecture.md)). An executable links it (`add_deps("host")`); modules never do.

It is static because log, threads and files are bound to the binary that links them. As a DLL it would bind only itself.

## Start and stop (`host.hpp`)

```cpp
zigzag::CHost host;
if (!host.start({.engineDir = exeDir / "../engine", .log = {.file = "logs/game.log"}})) {
    host.exit(1);
}
auto* vars = host.get<zigzag::IVarsFactory>("vars", zigzag::kVarsFactoryInterface);  // loaded on first use
// every frame or tick: host.pump();
host.exit(0);  // last call of main()
```

One `CHost` per process. `.profiler = true` also loads the [profiler](profiler.md) (`host.profiler()`, `nullptr` when it is not there); `startDrawing` then adds its panel to the debug UI.

## The game's files (`game_files.hpp`)

```cpp
host.start({.engineDir = zigzag::executableDir() / "engine"});
const auto game = zigzag::mountGameFiles(host);   // before anything reads a file
if (!game.refused.empty()) { /* a damaged pack: stop, or go on without a mod */ }
```

It mounts what lies next to the executable, the same call in development and in a shipped build ([building.md](building.md#shipping-a-game) makes both). Each one shadows those before it:

1. `*.pack` next to the executable, by name; `engine.pack` always first
2. `patches/*.pack`, by name
3. `mods/*.pack`, by name
4. loose folders: `looseFolders`, then the lines of the file `assets.mounts` (written by a debug build; real files, so hot reload works)

All of them lie above the `assets/` folders `CHost::start` finds from the working directory upward. `GameFilesDesc_t` changes the folder, the pack folders and the first priority. Compression is handed to `files.dll` when there is a pack. A pack that does not mount is logged and listed in `refused`; the others still mount.

`executableDir()` is the folder of the running executable, wherever it was started from.

## Online or offline: one code path

A game always has a server end and a client end ([session.md](session.md)); only the transport between them differs. `createSessionNetworks(factory, mode)` makes the transports:

| `ESessionMode` | Server's network | Client's network | Client connects to |
| --- | --- | --- | --- |
| `kOffline` | loopback | loopback | `""`, the server's port |
| `kListen` | loopback + sockets | loopback | `""`, the server's port |
| `kClient` | none | sockets | the server's address |
| `kDedicated` | sockets | none | |

```cpp
const auto ends = zigzag::createSessionNetworks(*networks, mode);
if (zigzag::hasServer(mode)) { /* server->start({.network = ends.server, ...}, port) */ }
if (zigzag::hasClient(mode)) { /* client->initialize({.network = ends.client, ...}); client->connect(address, port) */ }
```

Loopback opens no socket. Turn encryption on (`INetwork::setEncryption`) before `listen` / `connect`.

## Drawing modules (`drawing.hpp`)

`startDrawing(host, desc)` loads, initializes and wires the drawing modules in dependency order and returns their pointers (`Drawing_t`) or an error that names the module. If one fails, those already started are stopped.

```cpp
auto drawing = zigzag::startDrawing(host, {.window = {.title = "my game"}, .vars = vars, .debugui = true});
// every frame, after host.pump(): zigzag::pumpDrawing(*drawing);
zigzag::stopDrawing(*drawing);
```

`render3d`, `render2d`, `gui` and `debugui` choose what is loaded; a pointer that was not asked for is `nullptr`. `offscreen` starts without a window or `platform.dll` (tools, tests). A dedicated server does not call `startDrawing`.
