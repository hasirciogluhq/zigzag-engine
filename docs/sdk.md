# Using the engine in a project

Two ways to get it, the same engine either way:

- **From source, with xmake**: this repository is an xmake package repository. Modules are switched on and off per project.
- **The SDK archive** of a [release](https://github.com/hasirciogluhq/zigzag-engine/releases): headers, shared and static libraries, the pack tool and files for xmake, CMake, MSBuild and pkg-config. Nothing else has to be installed.

## What is in an archive

`zigzag-engine-<version>-windows-x64.zip`, `zigzag-engine-<version>-linux-x86_64.tar.gz`, each with a `.sha256` file.

```
include/          engine/interface, engine/core, engine/host, and glm (the engine's headers use it)
lib/              static: host, interface. Linked: core (Windows: core.lib, the import library)
                  Linux: also every module (libphysics.so, ...) and libSDL3.so.0
bin/              zigzag_pack. Windows: core.dll, every module (physics.dll, ...), SDL3.dll
debug/            Windows only: bin/ and lib/ for debug programs
assets/           the engine's shaders and fonts
rules/ packages/  xmake
lib/cmake/        find_package(zigzag-engine)
lib/pkgconfig/    Linux
msbuild/          Windows: zigzag-engine.props
share/zigzag-engine/  modules.txt (the modules and what each one needs), licenses/ (ship these texts with your game)
```

**Modules are always shared libraries.** Each one is loaded at run time and keeps its own registry ([architecture.md](architecture.md)), so there is no static build of `physics`. What a game links is static: `host` and `interface`, plus `core`.

| | Needed |
| --- | --- |
| Linux | x86_64, glibc 2.39 / GCC 14's libstdc++ or newer (Ubuntu 24.04, Debian 13, Fedora 40) |
| Windows | x64, Visual Studio 2022 17.14 or newer, `/MD` (`/MDd` with the `debug/` libraries) |
| Compiler | the same C++ runtime library as the engine: standard types (`std::string`, `std::vector`) cross module borders. On Linux that is libstdc++, not libc++; MinGW does not work with the Windows archive |

## xmake

```lua
add_rules("mode.debug", "mode.release")
set_languages("c++26")
if is_plat("windows") then
    set_runtimes(is_mode("debug") and "MDd" or "MD")
end

add_repositories("zigzag https://github.com/hasirciogluhq/zigzag-engine.git")  -- or the folder of an unpacked SDK
add_requires("zigzag-engine", {configs = {preset = "3d", audio = false}})

target("mygame")
    set_kind("binary")
    add_rules("@zigzag-engine/game")
    add_files("src/*.cpp")
    add_packages("zigzag-engine")
    set_values("zigzag.modules", "render", "physics")  -- optional: ship only these and what they need
```

### Package configs

They exist when the package is built from source. An SDK archive has every module; choose there with `zigzag.modules`.

| Config | Values |
| --- | --- |
| `preset` | `full` (default), `3d`, `2d`, `server` |
| one per module: `physics`, `audio`, `gui`, ... | `true` / `false`; unset: the preset decides |

A module brings what it needs (`render` brings `graphics`, `shaders`, ...) and is left out when something it needs is turned off. Libraries of modules that are off are neither downloaded nor built. The table is `xmake/modules.lua`.

### Rules

| Rule | Use |
| --- | --- |
| `@zigzag-engine/game` | On the executable. Puts the modules and assets next to it: loose files with hot reload in debug, packs in a folder ready to ship otherwise ([building.md](building.md#shipping-a-game)) |
| `@zigzag-engine/module` | On a shared library of the game's own that exposes interfaces like an engine module |

```lua
target("weather")                      -- weather.dll / libweather.so, loaded with host.get<IWeather>("weather", ...)
    set_kind("shared")
    add_rules("@zigzag-engine/module")
    add_files("src/weather/*.cpp")
    add_packages("zigzag-engine")

target("mygame")
    -- ...
    add_deps("weather", {inherit = false})   -- built first and copied into engine/
```

## CMake (3.25 or newer)

```cmake
find_package(zigzag-engine REQUIRED)      # -DCMAKE_PREFIX_PATH=<sdk>
add_executable(mygame main.cpp)
target_link_libraries(mygame PRIVATE zigzag::engine)
zigzag_deploy(mygame MODULES render physics ASSETS assets)
```

`zigzag_deploy` puts `engine/`, `engine.pack` and, with `ASSETS`, `mygame.pack` next to the executable. Without `MODULES` it copies all of them. Debug configurations use `debug/` on Windows.

## Visual Studio (MSBuild)

Property Manager → Add Existing Property Sheet → `<sdk>\msbuild\zigzag-engine.props`. It sets the include and library folders, links the engine and copies the modules and `engine.pack` next to the program after a build.

## Anything else

Include `include/`, link `host`, `interface`, `core` in this order (Linux: and `-ldl -lpthread`). `pkg-config --cflags --libs zigzag-engine` prints it. Then lay the files out the way `mountGameFiles` expects ([host.md](host.md#the-games-files-game_fileshpp)):

```
mygame            Linux: linked with -Wl,-rpath,$ORIGIN/engine     Windows: core.dll next to it
engine/           the modules and SDL3
engine.pack       zigzag_pack build engine.pack <sdk>/assets
```

## Making an archive

```
xmake sdk                                   # dist/zigzag-engine-<version>-<plat>-<arch>.tar.gz or .zip
xmake sdk -o folder -- --preset=server      # after --: options of xmake f
```

It builds in its own configuration (`build/sdk`), so the one you develop with stays as it is. CI builds `src/tests/sdk` against every archive with each of the build tools above.
