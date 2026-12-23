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

Output goes to `out/<plat>-<arch>-<mode>/{engine,tests,logs}`.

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
