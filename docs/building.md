# Building

## Toolchain

- A C++26 compiler (the project is built with Apple Clang on macOS).
- [xmake](https://xmake.io). It downloads and builds the libraries below on the first configure.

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

## Shipping a game

`xmake/rules/game.lua` is the build rule of a game that uses the engine as an xmake package:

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
```

The game calls `mountGameFiles(host)` ([host.md](host.md)) and does not care which build it is:

| Mode | What the rule makes |
| --- | --- |
| debug | Next to the executable: `engine/` (the modules) and `assets.mounts`, which names the package's and the game's asset folders. They are mounted in place: nothing is copied, an edited file is hot-reloaded |
| any other | `build/dist/<target>-<plat>-<arch>/`: the executable, `engine/`, `engine.pack` (the engine's shaders and fonts), `<target>.pack` (everything in the asset folders). No loose assets. **This folder is what ships** |

- `xmake run` starts the debug executable, or the one in the shipped folder. On macOS it starts without `DYLD_LIBRARY_PATH` (xmake sets it to the engine's lib folder, and macOS would then load our `libcompression.dylib` in place of the system's); the executable finds the engine through its rpath.
- A pack is rebuilt only when one of its files changed. `patches/` and `mods/` in the shipped folder are left alone.
- **macOS:** the libraries the modules take from Homebrew (Assimp, SDL3, ...) are copied into `engine/` and the binaries are pointed at the copies and signed ad hoc, so the folder runs on a Mac without Homebrew. Signing with a developer identity and notarization are the game's.
- **Linux, Windows:** the rule copies the modules but not the system libraries they need; not run there yet.
- The debug file `assets.mounts` holds paths of the build machine: never ship a debug build.

### In a package recipe

The recipe must install the tool, the engine's assets and the rule next to the modules:

```lua
on_install(function (package)
    local targets = {"zigzag_pack"}                                      -- -> bin/zigzag_pack
    for _, dir in ipairs(os.dirs("src/engine/*")) do
        table.insert(targets, path.filename(dir))                        -- -> lib/
    end
    import("package.tools.xmake").install(package, {kind = "shared"}, {target = targets})
    os.cp("assets/shaders", package:installdir("assets"))                -- -> engine.pack
    os.cp("assets/fonts", package:installdir("assets"))
    os.rm(path.join(package:installdir("assets"), "shaders", "test_*"))  -- test fixtures
    os.cp("xmake/rules/*.lua", package:installdir("rules"))              -- -> add_rules("@zigzag-engine/game")
    -- ... and the headers of interface, core and host
end)
```

xmake loads the files in a package's `rules/` folder by itself; the package must be called `zigzag-engine`.

## Platforms

| Platform | Window and input (`platform`) | GPU (`graphics`) and shaders | State |
| --- | --- | --- | --- |
| macOS | SDL3 | SDL_GPU / Metal; HLSL compiled to MSL | Built and tested here |
| iOS | SDL3 (touch, sensors, safe area, lifecycle) | Same Metal backend and shaders | Code is written for it; not built or run yet |
| Linux, Android | SDL3 | SDL_GPU / Vulkan; the same HLSL compiled to SPIR-V | Code is written for it; not built or run yet |
| Windows | SDL3 | SDL_GPU / Vulkan with SPIR-V. D3D12 needs DXIL, which the shader compiler does not produce yet | Code is written for it; not built or run yet |

What "written for it" means for the platform layer: it uses only SDL3 calls that exist on all five systems, sizes are split into points and pixels, phones get a full-screen window, the safe area, the on-screen keyboard, touch, sensors, and lifecycle events delivered immediately. See [platform.md](platform.md).

Known work left before phones and Windows run a full game:

- **Shaders on D3D12**: `shadercompiler.dll` produces SPIR-V and MSL. DXIL needs DirectXShaderCompiler behind the same interface ([shaders.md](shaders.md)).
- **Shaders on phones**: ship the shader cache (`shaders.dll` reads it without the compiler) instead of compiling on the device.
- **Assets on Android**: `files.dll` mounts folders of the file system; files inside an APK must be read through SDL's IO instead.
- **Packaging**: on iOS the modules ship as embedded frameworks, on Android as `.so` files inside the APK; a host for those systems has to load them from there and provide the platform entry point (`SDL_main`).
