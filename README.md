# zigzag

A game engine built as a set of independent shared libraries. Each part (window and input, GPU, shaders, materials, lighting, 3D and 2D renderers, GUI, text, physics, audio, network, assets, log) is its own DLL behind a small versioned interface, so a game loads only what it uses.

- C++26, built with [xmake](https://xmake.io)
- Window and input on SDL3, rendering on SDL_GPU, physics on Jolt
- Unit and end-to-end tests with GoogleTest

## Quick start

```
xmake f -m debug
xmake build
xmake test
```

Requirements and platform notes are in [docs/building.md](docs/building.md).

## Use it in a game

```lua
add_repositories("zigzag https://github.com/hasirciogluhq/zigzag-engine.git")
add_requires("zigzag-engine", {configs = {preset = "3d", audio = false}})

target("mygame")
    set_kind("binary")
    add_rules("@zigzag-engine/game")
    add_files("src/*.cpp")
    add_packages("zigzag-engine")
```

Every [release](https://github.com/hasirciogluhq/zigzag-engine/releases) also has ready-made Windows and Linux archives for CMake, Visual Studio and any other build tool: [docs/sdk.md](docs/sdk.md).

## Documentation

Everything is under [docs/](docs/README.md):

| | |
| --- | --- |
| [Architecture](docs/architecture.md) | Layout, modules, the interface system |
| [Building](docs/building.md) | Toolchain, libraries, platforms, shipping a game |
| [Using the engine](docs/sdk.md) | xmake package and rules, choosing modules, SDK archives, CMake, MSBuild |
| [Releasing](docs/releasing.md) | Versions, changelog, CI |
| [Testing](docs/testing.md) | Unit and end-to-end tests |
| [Platform](docs/platform.md) | Window, displays, input devices, system |
| [Graphics](docs/graphics.md), [shaders](docs/shaders.md), [materials](docs/materials.md), [lighting](docs/lighting.md), [post effects](docs/postfx.md) | The GPU and everything a picture is made of |
| [Rendering](docs/rendering.md) | The 3D renderer |
| [2D](docs/2d.md), [2D physics](docs/physics2d.md) | Sprites, tilemaps, 2D camera, Box2D |
| [GUI](docs/gui.md), [text](docs/text.md), [debug UI](docs/debugui.md) | The player GUI, fonts and layout, developer tools |
| [Networking](docs/networking.md) | TCP + UDP transport, coroutines |
| [Online sessions](docs/session.md) | Server / client session, replication, prediction |
| [Variables](docs/vars.md) | Typed settings, console, profiles |
| [Threads](docs/threads.md) | Shared worker pool, main-thread queue, locks |
| [Encryption and secrets](docs/security.md) | Encrypted connections, secrets at rest |
| [Files](docs/files.md) | Mounts, reading, writing, file watching, pack files |
| [Compression](docs/compression.md) | zstd, LZ4, gzip, zlib, Brotli |
| [World](docs/world.md) | Entities, transform hierarchy, pawn / controller |
| [Maps](docs/map.md) | Maps as data: entities, properties, chunks, JSON and binary files, spawning |
| [Visibility](docs/visibility.md) | Culling and spatial queries |
| [Physics](docs/physics.md) | Characters, static world, ray tests |
| [Animation](docs/animation.md) | Skinned models and pose math |
| [Gameplay helpers](docs/gameplay.md) | Launch options, primitive meshes, particles, audio |
| [Logging](docs/logging.md) | Log macros, levels, files |
| [Profiler](docs/profiler.md) | CPU scopes, counters, frame times, Perfetto captures |
| [Conventions](docs/conventions.md) | Language rules and naming |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) and the [Code of Conduct](CODE_OF_CONDUCT.md). Security problems: [SECURITY.md](SECURITY.md).

## License

[Apache License 2.0](LICENSE)
