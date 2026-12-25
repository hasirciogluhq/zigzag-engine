# Building

## Toolchain

- A C++26 compiler (the project is built with Apple Clang on macOS).
- [xmake](https://xmake.io). It downloads and builds the libraries below on the first configure.

**Linux:** SDL needs the headers of X11, Wayland and the sound systems. On Ubuntu and Debian: `sudo apt install $(cat .github/linux-packages.txt)`. They are not needed to use an SDK archive.

**Windows:** run xmake from PowerShell or cmd, not from Git Bash (xmake takes that for MSYS).

## Libraries

| Library | Used by | Notes |
| --- | --- | --- |
| SDL3 (`libsdl3`) | `platform`, `graphics` (SDL_GPU), `debugui` (ImGui's input backend) | 3.4 or newer |
| GLM | everything | |
| EnTT | `world` | |
| Jolt Physics (`joltphysics`) | `physics` | |
| miniaudio | `audio` | |
| Assimp | `assets` | from the system: `brew install assimp` (the xmake recipe pulls in minizip, which fails on the zlib lookup) |
| spdlog | `log` only | |
| stb | `assets` (images) | |
| Dear ImGui (`imgui`, config `sdl3`) | `debugui`, `profiler` (its panel) | |
| glslang, SPIRV-Cross | `shadercompiler` | HLSL → SPIR-V → MSL. DirectXShaderCompiler has no xmake package for macOS arm64, so DXIL is not produced |
| FreeType, HarfBuzz, SheenBidi | `text` | |
| Yoga | `gui` | flexbox layout |
| Box2D | `physics2d` | v3 |
| nlohmann_json | `materials`, `assets`, `gui`, `map`, `profiler` | material files, atlases and tilemaps, screen files, maps, names in a capture |
| zstd, LZ4, Brotli, zlib | `compression` | zlib is the system one |
| GoogleTest (`gtest`) | tests only | |

## Commands

```
xmake f -m debug        # or -m release
xmake build
xmake test              # unit_tests + e2e_tests
xmake run unit_tests
xmake run e2e_tests     # one suite: xmake run e2e_tests --gtest_filter=Physics.*
```

Build only the engine and its tests (skips `./example-game`): `xmake build unit_tests e2e_tests`.

Output goes to `out/<plat>-<arch>-<mode>/{engine,tools,tests,logs}`.

A checkout inside another xmake project (a git worktree, a submodule) needs `-P .` after the action (`xmake f -P . ...`): xmake otherwise takes the outer project.

## Choosing modules

```
xmake f --preset=server                    # full (default), 3d, 2d or server
xmake f --preset=3d --audio=n --engine=y   # one option per module: y, n or auto (the preset decides)
xmake f --tests=n --tools=n --example=n    # leave out the tests, zigzag_pack, example-game/
```

- `xmake/modules.lua` is the table behind it: the modules, the libraries they link, the modules they need, the presets.
- A module turns on what it needs. It is left out when something it needs is turned off.
- `log`, `threads` and `files` are always built. `--tools=y` brings `compression`.
- Only the libraries of modules that are on are downloaded.
- `e2e_tests` and `example-game/` need every module: they exist only in a full build.
- Windows: everything uses the DLL runtime (`/MD`, debug `/MDd`), because standard types cross module borders.

## Shipping a game

`xmake/rules/game.lua` is the build rule of a game that uses the engine as an xmake package ([sdk.md](sdk.md)):

```lua
add_requires("zigzag-engine")

target("mygame")
    set_kind("binary")
    add_rules("@zigzag-engine/game")
    add_files("src/*.cpp")
    add_packages("zigzag-engine")
    set_values("zigzag.assets", "assets")              -- folders of files (default: assets); a later one wins
    set_values("zigzag.exclude", "*.psd", "source/*")  -- optional: never shipped
    set_values("zigzag.files", "LICENSE.txt")          -- optional: copied as they are next to the executable
    set_values("zigzag.modules", "render", "physics")  -- optional: only these modules and what they need
```

The game calls `mountGameFiles(host)` ([host.md](host.md)) and does not care which build it is:

| Mode | What the rule makes |
| --- | --- |
| debug | Next to the executable: `engine/` (the modules) and `assets.mounts`, which names the package's and the game's asset folders. They are mounted in place: nothing is copied, an edited file is hot-reloaded |
| any other | `build/dist/<target>-<plat>-<arch>/`: the executable, `engine/`, `engine.pack` (the engine's shaders and fonts), `<target>.pack` (everything in the asset folders). No loose assets. **This folder is what ships** |

- `xmake run` starts the debug executable, or the one in the shipped folder. On macOS it starts without `DYLD_LIBRARY_PATH` (xmake sets it to the engine's lib folder, and macOS would then load our `libcompression.dylib` in place of the system's); the executable finds the engine through its rpath.
- A pack is rebuilt only when one of its files changed. `patches/` and `mods/` in the shipped folder are left alone.
- **macOS:** the libraries the modules take from Homebrew (Assimp, SDL3, ...) are copied into `engine/` and the binaries are pointed at the copies and signed ad hoc, so the folder runs on a Mac without Homebrew. Signing with a developer identity and notarization are the game's.
- **Linux, Windows:** the rule copies the modules but not the system's C++ runtime (Windows: the Visual C++ Redistributable). CI builds and runs a small console program this way, not a game with a window.
- **Add-ons:** a package that brings its own modules for the engine installs the file `share/zigzag-engine/addon.txt` (its content is not read). `add_packages("zigzag-engine", "my-addon")` is then all a game writes: the shared libraries in the add-on's `lib/` (Windows: `bin/`) go into `engine/`, its `assets/` folder is mounted after the engine's or packed into `engine.pack`. `zigzag.modules` does not filter them.
- The debug file `assets.mounts` holds paths of the build machine: never ship a debug build.

The package recipe is `packages/z/zigzag-engine/xmake.lua` ([sdk.md](sdk.md)); `xmake install -o <folder>` puts everything it needs into a folder. xmake loads the files in a package's `rules/` folder by itself.

## Platforms

| Platform | Window and input (`platform`) | GPU (`graphics`) and shaders | State |
| --- | --- | --- | --- |
| macOS | SDL3 | SDL_GPU / Metal; HLSL compiled to MSL | Built and tested here |
| iOS | SDL3 (touch, sensors, safe area, lifecycle) | Same Metal backend and shaders | Code is written for it; not built or run yet |
| Linux | SDL3 | SDL_GPU / Vulkan; the same HLSL compiled to SPIR-V | Built and tested in CI, without a GPU: drawing is not tried yet |
| Windows | SDL3 | SDL_GPU / Vulkan with SPIR-V. D3D12 needs DXIL, which the shader compiler does not produce yet | Built and tested in CI, without a GPU: drawing is not tried yet |
| Android | SDL3 | Same Vulkan backend and shaders as Linux | Code is written for it; not built or run yet |

What "written for it" means for the platform layer: it uses only SDL3 calls that exist on all five systems, sizes are split into points and pixels, phones get a full-screen window, the safe area, the on-screen keyboard, touch, sensors, and lifecycle events delivered immediately. See [platform.md](platform.md).

Known work left before phones and Windows run a full game:

- **Shaders on D3D12**: `shadercompiler.dll` produces SPIR-V and MSL. DXIL needs DirectXShaderCompiler behind the same interface ([shaders.md](shaders.md)).
- **Shaders on phones**: ship the shader cache (`shaders.dll` reads it without the compiler) instead of compiling on the device.
- **Assets on Android**: `files.dll` mounts folders of the file system; files inside an APK must be read through SDL's IO instead.
- **Packaging**: on iOS the modules ship as embedded frameworks, on Android as `.so` files inside the APK; a host for those systems has to load them from there and provide the platform entry point (`SDL_main`).
