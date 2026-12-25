set_project("zigzag")
set_version("0.1.0")
set_languages("c++26")

add_rules("mode.debug", "mode.release")
-- Include root is src/:  #include "engine/render/..."  #include "engine/interface/..."
add_includedirs("src")

-- zlib: use the system zlib (macOS SDK).
add_requires("zlib", {system = true})
-- Compression codecs behind compression.dll: never home-made.
add_requires("zstd", "lz4", "brotli")
add_requires("glm")
-- assimp: the xmake recipe pulls in minizip, so we use Homebrew's assimp through pkg-config.
add_requires("assimp", {system = true})
add_requires("libsdl3")
-- ECS, physics (collision) and audio: ready-made libraries.
add_requires("entt")
add_requires("joltphysics")
add_requires("miniaudio")
-- Log: async, multi-threaded, ready-made sinks (console + rotating file).
add_requires("spdlog")
-- Cryptography: never home-made. crypto.dll and secrets.dll are thin layers over libsodium.
add_requires("libsodium")
-- Image decoding (stb_image) in assets.dll.
add_requires("stb")
-- Dear ImGui (debugui.dll): developer UI. Official input backend imgui_impl_sdl3; drawing goes through draw2d.dll.
add_requires("imgui", {configs = {sdl3 = true}})
-- Shader toolchain (shadercompiler.dll): HLSL -> SPIR-V (glslang), SPIR-V -> MSL + reflection (SPIRV-Cross).
add_requires("glslang", "spirv-cross")
-- Text (text.dll): rasterizing, shaping, bidirectional text. Never home-made.
add_requires("freetype", "sheenbidi")
add_requires("harfbuzz", {configs = {freetype = true}})
-- GUI layout (gui.dll): flexbox.
add_requires("yoga")
-- 2D physics (physics2d.dll). Pinned: 3.2 renames calls and changes callback signatures physics2d uses.
add_requires("box2d v3.1.1")
-- JSON (assets.dll: atlases, tilemaps; materials.dll, gui.dll, map.dll: their files).
add_requires("nlohmann_json")
-- Tests (src/tests): unit + end-to-end. `main = true` gives unit_tests its main(); e2e_tests has its own.
add_requires("gtest", {configs = {main = true}})

local function is_gcc_like()
    return not is_plat("windows")
end

-- Output layout: out/<plat>-<arch>-<mode>/engine/  engine DLLs
--               out/<plat>-<arch>-<mode>/tools/   command line tools (zigzag_pack)
--               out/<plat>-<arch>-<mode>/tests/   engine tests
--               out/<plat>-<arch>-<mode>/game/    the example game, when example-game/ exists (example-game/xmake.lua)
-- Build intermediates stay in xmake's own build/<plat>/<arch>/<mode> layout.
local outdir = "$(projectdir)/out/$(plat)-$(arch)-$(mode)"
local enginedir = outdir .. "/engine"
local testdir = outdir .. "/tests"

-- Engine DLLs sit side by side; everything else finds the engine through ../engine.
local function engine_rpath()
    add_rpathdirs("@loader_path", "@executable_path")
end
local function test_rpath()
    add_rpathdirs("@loader_path", "@executable_path", "@loader_path/../engine", "@executable_path/../engine")
end

-- ===========================================================================
-- ENGINE (src/engine/): every module is a shared library behind an interface. No game code, no executables.
-- ===========================================================================

-- Static: CreateInterface registry (must be local to each module), CModule (dlopen), engine interfaces.
target("interface")
    set_kind("static")
    set_targetdir(enginedir)
    add_files("src/engine/interface/*.cpp")
    add_headerfiles("src/engine/interface/*.hpp")
    add_packages("glm", {public = true})

-- The foundation (src/engine/core): pure shared types and math. The one shared library that is LINKED by modules
-- and hosts instead of loaded; it has no interface.
target("core")
    set_kind("shared")
    set_targetdir(enginedir)
    -- Windows: core.dll. macOS/Linux: libcore.dylib/.so (the name the -lcore link expects).
    if is_plat("windows") then set_prefixname("") end
    add_defines("CORE_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_files("src/engine/core/**.cpp")
    add_headerfiles("src/engine/core/**.hpp")
    add_packages("glm", {public = true})
    engine_rpath()

-- The host library: what every executable does the same way (services, modules by name, session transports, wiring of
-- the drawing modules). Static: log, threads, files and the module registry are bound per linked binary, so this code
-- must live inside the executable that uses it. Optional; no module links it.
target("host")
    set_kind("static")
    set_targetdir(enginedir)
    add_deps("interface", "core", {public = true})
    add_files("src/engine/host/*.cpp")
    add_headerfiles("src/engine/host/*.hpp")
    add_packages("glm", {public = true})

-- Files: the virtual file system (mounts, reading, writing, watching). Interface: Files001.
-- Hosts start it after the thread pool; other modules bind through BindFiles.
target("files")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("FILES_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/files/*.cpp")
    add_headerfiles("src/engine/files/*.hpp")
    engine_rpath()

-- Compression: one interface over ready-made codecs (zstd, LZ4, gzip / zlib, Brotli). Interface: Compression001.
target("compression")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("COMPRESSION_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/compression/*.cpp")
    add_headerfiles("src/engine/compression/*.hpp")
    add_packages("zstd", "lz4", "zlib", "brotli")
    engine_rpath()

-- Animation: sampling, blending, animators, graphs, root motion, IK, 2D frame clips. Interface: Animation001.
-- The data types (skeleton, clip, pose) are in core.
target("animation")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("ANIMATION_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface", "core")
    add_files("src/engine/animation/*.cpp")
    add_headerfiles("src/engine/animation/*.hpp")
    add_packages("glm")
    engine_rpath()

-- World: entities, transform hierarchy, names and tags, pawn / controller. EnTT stays inside. Interface: WorldFactory001.
target("world")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("WORLD_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/world/*.cpp")
    add_headerfiles("src/engine/world/*.hpp")
    add_packages("entt", "glm")
    engine_rpath()

-- Visibility: culling (frustum, distance, layers, occlusion, LOD) and spatial queries. Pure CPU. Interface: VisibilityFactory001.
target("visibility")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("VISIBILITY_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/visibility/*.cpp")
    add_headerfiles("src/engine/visibility/*.hpp")
    add_packages("glm")
    engine_rpath()

-- Log (spdlog, async). Interface: Log001. Hosts load this first; other modules bind through BindLog.
target("log")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("LOG_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/log/*.cpp")
    add_packages("spdlog")
    engine_rpath()

-- Threads: the one worker pool, main-thread queue and locks every module shares. Interface: Threads001.
-- Hosts start it right after the log; other modules bind through BindThreads.
target("threads")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("THREADS_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/threads/*.cpp")
    engine_rpath()

-- Network (TCP + UDP, one port). Interface: Network001. Carries only bytes; the protocol belongs to the user.
target("network")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("NETWORK_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/network/*.cpp")
    add_headerfiles("src/engine/network/*.hpp")
    engine_rpath()

-- Cryptographic building blocks (libsodium): key exchange, authenticated encryption, signatures. Interface: Crypto001.
target("crypto")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("CRYPTO_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/crypto/*.cpp")
    add_packages("libsodium")
    engine_rpath()

-- Credentials and other secrets encrypted at rest (libsodium: Argon2id + XChaCha20-Poly1305). Interface: SecretsFactory001.
target("secrets")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("SECRETS_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/secrets/*.cpp")
    add_packages("libsodium")
    engine_rpath()

-- Typed settings and console commands. Interface: VarsFactory001.
target("vars")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("VARS_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/vars/*.cpp")
    add_headerfiles("src/engine/vars/*.hpp")
    engine_rpath()

-- Snapshots, delta, clock, interpolation, prediction: bytes in, bytes out, no sockets. Interface: ReplicationFactory001.
target("replication")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("REPLICATION_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/replication/*.cpp")
    add_headerfiles("src/engine/replication/*.hpp")
    add_packages("glm")
    engine_rpath()

-- The engine runtime (src/engine/engine): the two ends of an online session, on network + vars + replication
-- (handed in by the host). Everything a game's client and server send each other goes through it.
-- Interfaces: EngineToServer001, EngineToClient001.
target("engine")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("ENGINE_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/engine/*.cpp")
    add_headerfiles("src/engine/engine/*.hpp")
    engine_rpath()

-- Dynamic modules: each one exports CreateInterface.
-- They do not link each other; they talk through interfaces via the host.
target("platform")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("PLATFORM_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/platform/*.cpp")
    add_headerfiles("src/engine/platform/*.hpp")
    add_packages("libsdl3", "glm")
    engine_rpath()

target("render")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("RENDER_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/render/**.cpp")
    add_headerfiles("src/engine/render/**.hpp")
    add_packages("glm")
    engine_rpath()

target("particles")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("PARTICLES_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/particles/*.cpp")
    add_headerfiles("src/engine/particles/*.hpp")
    add_packages("glm")
    engine_rpath()

-- Asset loading (Assimp): model files. Interface: Assets001.
target("assets")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("ASSETS_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface", "core")
    add_files("src/engine/assets/*.cpp")
    add_headerfiles("src/engine/assets/*.hpp")
    add_packages("assimp", "glm", "stb", "nlohmann_json")
    engine_rpath()

-- Audio (miniaudio). Interface: Audio001.
target("audio")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("AUDIO_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/audio/*.cpp")
    add_headerfiles("src/engine/audio/*.hpp")
    add_packages("miniaudio")
    engine_rpath()

-- The drawing and 2D modules. One shape for all: src/engine/<name>/**.cpp, <NAME>_BUILD, deps and packages.
local function engine_module(name, deps, packages)
    target(name)
        set_kind("shared")
        set_targetdir(enginedir)
        if is_plat("windows") then set_prefixname("") end
        add_defines(name:upper() .. "_BUILD")
        if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
        add_deps(table.unpack(deps))
        add_files("src/engine/" .. name .. "/**.cpp")
        add_headerfiles("src/engine/" .. name .. "/**.hpp")
        add_packages(table.unpack(packages))
        engine_rpath()
    target_end()
end

-- The GPU: the only module that touches SDL_GPU. Interface: Graphics001.
engine_module("graphics", {"interface"}, {"libsdl3", "glm"})
-- Shader toolchain (HLSL -> SPIR-V -> MSL), optional at run time. Interface: ShaderCompiler001.
engine_module("shadercompiler", {"interface"}, {"glslang", "spirv-cross"})
target("shadercompiler")
    add_defines("ENABLE_HLSL")  -- glslang declares its HLSL calls only under it
    add_links("glslang-default-resource-limits")  -- the package does not link it
target_end()
-- Shader library: names -> bytecode, variants, cache, hot reload. Interface: Shaders001.
engine_module("shaders", {"interface"}, {"glm"})
-- Fonts and text (FreeType, HarfBuzz, SheenBidi), no GPU. Interface: Text001.
engine_module("text", {"interface"}, {"freetype", "harfbuzz", "sheenbidi", "glm"})
-- The one low-level 2D drawer. Interface: Draw2D001.
engine_module("draw2d", {"interface"}, {"glm"})
-- Materials, lights and shadows, post-processing. Interfaces: Materials001, Lighting001, PostFx001.
engine_module("materials", {"interface"}, {"glm", "nlohmann_json"})
engine_module("lighting", {"interface"}, {"glm"})
engine_module("postfx", {"interface"}, {"glm"})
-- The engine's own retained GUI (Yoga layout). Interface: Gui001.
engine_module("gui", {"interface"}, {"yoga", "glm", "nlohmann_json"})
-- Developer UI: Dear ImGui, input through its SDL3 backend, drawing through draw2d. Interface: DebugUI001.
engine_module("debugui", {"interface"}, {"imgui", "libsdl3", "glm"})
-- CPU profiler: scopes, counters, frame times, Chrome trace export, a debug UI panel (ImGui calls on debugui's context).
-- Optional; bound to every module through BindProfiler. Interface: Profiler001.
engine_module("profiler", {"interface"}, {"imgui", "nlohmann_json"})
-- The 2D scene renderer: sprites, tilemaps, 2D text and lights, drawn through draw2d. Interface: Renderer2D001.
engine_module("render2d", {"interface", "core"}, {"glm"})
-- 2D physics (Box2D). Interface: Physics2DFactory001.
engine_module("physics2d", {"interface"}, {"box2d", "glm"})
-- Maps as data: entities, properties and chunks, JSON and binary files. Interface: Map001.
engine_module("map", {"interface"}, {"glm", "nlohmann_json"})

-- Physics / collision (Jolt). Interface: Physics001.
target("physics")
    set_kind("shared")
    set_targetdir(enginedir)
    if is_plat("windows") then set_prefixname("") end
    add_defines("PHYSICS_BUILD")
    if is_gcc_like() then add_cxflags("-fvisibility=hidden") end
    add_deps("interface")
    add_files("src/engine/physics/*.cpp")
    add_headerfiles("src/engine/physics/*.hpp")
    add_packages("joltphysics", "glm")
    engine_rpath()

-- ===========================================================================
-- TOOLS (tools/): command line programs for building games. They use the engine like any host.
-- ===========================================================================

-- zigzag_pack: folders -> one pack file (docs/files.md). Runs from the build tree (../engine) and from an installed
-- package (bin/ next to lib/).
target("zigzag_pack")
    set_kind("binary")
    set_targetdir(outdir .. "/tools")
    add_deps("core", "interface", "host")
    add_deps("log", "threads", "files", "compression", {inherit = false})
    add_files("tools/pack/*.cpp")
    add_rpathdirs("@loader_path/../engine", "@loader_path/../lib")

-- ===========================================================================
-- ENGINE TESTS (src/tests/): depend on the engine only.
-- ===========================================================================

-- GoogleTest. Run one suite with `xmake run unit_tests` / `xmake run e2e_tests`, or both with `xmake test`.
-- The run directory is the repo root, so assets/ (font, robot.glb) is found.

-- Unit tests: plain engine code (core.dll + the interface lib), no module is loaded. One file per subject.
target("unit_tests")
    set_kind("binary")
    set_targetdir(testdir)
    add_deps("core", "interface")
    add_files("src/tests/unit/*.cpp")
    add_packages("gtest")
    test_rpath()
    set_rundir("$(projectdir)")
    add_tests("default", {rundir = os.projectdir()})

-- End-to-end tests: load the real engine DLLs from out/.../engine and use them through their interfaces, like a host.
-- The modules are listed only so they are built first; nothing here links them.
target("e2e_tests")
    set_kind("binary")
    set_targetdir(testdir)
    add_deps("core", "interface", "host")
    add_deps("log", "network", "platform", "render", "particles", "assets", "audio", "physics", "vars", "replication", "engine",
             "crypto", "secrets", "threads", "files", "compression", "animation", "world", "visibility",
             "graphics", "shadercompiler", "shaders", "text", "draw2d", "materials", "lighting", "postfx", "gui", "debugui",
             "physics2d", "render2d", "map", "profiler", "zigzag_pack", {inherit = false})
    add_files("src/tests/e2e/*.cpp")
    -- libsdl3: platform_test.cpp and debugui_test.cpp post the events a keyboard, mouse or touch screen would send.
    -- imgui: debugui_test.cpp calls ImGui directly on debugui's context.
    -- nlohmann_json: profiler_test.cpp parses the exported trace.
    add_packages("gtest", "libsdl3", "glm", "imgui", "nlohmann_json")
    test_rpath()
    set_rundir("$(projectdir)")
    add_tests("default", {rundir = os.projectdir()})

-- ===========================================================================
-- EXAMPLE GAME (example-game/): uses the engine, is not part of it. Built only when the folder is there.
-- ===========================================================================
if os.isdir(path.join(os.scriptdir(), "example-game")) then
    includes("example-game")
end
