set_project("zigzag")
set_version("1.0.0-rc.1") -- x-release-please-version
set_languages("c++26")

add_rules("mode.debug", "mode.release")
-- Include root is src/:  #include "engine/render/..."  #include "engine/interface/..."
add_includedirs("src")

if is_plat("windows") then
    -- std types cross module borders, so every module, the host and the game share one C++ runtime: the DLL one.
    set_runtimes(get_config("runtimes") or (is_mode("debug") and "MDd" or "MD"))
    add_defines("NOMINMAX", "WIN32_LEAN_AND_MEAN", "_CRT_SECURE_NO_WARNINGS")
    add_cxflags("/utf-8", "/bigobj", {tools = {"cl", "clang_cl"}})
end

option("tests")
    set_default(true)
    set_showmenu(true)
    set_description("Build unit_tests and e2e_tests (e2e_tests only when every module is built)")
option("tools")
    set_default(true)
    set_showmenu(true)
    set_description("Build the command line tools (zigzag_pack; brings the compression module)")
option("example")
    set_default(true)
    set_showmenu(true)
    set_description("Include example-game/ when the folder is there and every module is built")
option_end()

-- The table of modules, --preset and one option per module.
includes("xmake/modules.lua")
includes("xmake/tasks/sdk.lua")

local enabled = zigzag_enabled_modules()
if has_config("tools") then
    enabled.compression = true
end
local full = true
for _, module in ipairs(zigzag_modules) do
    full = full and enabled[module.name]
end

-- ===========================================================================
-- PACKAGES: only those the enabled modules link. What each one is for: docs/building.md, "Libraries".
-- ===========================================================================

local package_configs = {
    -- One SDL per process: platform, graphics and debugui must share it, so it is never linked statically.
    libsdl3 = {shared = true},
    -- Its static library is built for executables (-fPIE) there: it cannot go into crypto and secrets.
    libsodium = is_plat("linux") and {shared = true} or nil,
    imgui = {sdl3 = true},
    harfbuzz = {freetype = true},
}
-- Pinned: a build next month uses the same libraries, and an update is a change of its own.
local package_versions = {
    box2d = "v3.1.1",  -- 3.2 changed the pre-solve callback and world positions (physics2d)
    entt = "v4.0.0",
    glm = "1.0.3",
    glslang = "1.4.335+0",
    imgui = "v1.92.9+b-docking",
    joltphysics = "v5.7.0",
    miniaudio = "0.11.26",
    sheenbidi = "v3.0.0",
    ["spirv-cross"] = "1.3.268+0",
    spdlog = "v1.17.0",
    stb = "2026.03.18",
    yoga = "v3.2.1",
}
if not is_plat("macosx") then  -- there these may come from Homebrew, in the version it has
    table.join2(package_versions, {
        assimp = "v6.0.6", brotli = "v1.2.1", freetype = "2.14.1", harfbuzz = "15.2.0", libsdl3 = "3.4.20",
        libsodium = "1.0.22", lz4 = "v1.11.1", nlohmann_json = "v3.12.0", zlib = "v1.4", zstd = "v1.6.0",
    })
end
-- macOS: zlib from the SDK; assimp from Homebrew, because the xmake recipe's minizip fails on the zlib lookup there.
local system_packages = is_plat("macosx") and {zlib = true, assimp = true} or {}

local required = {glm = true}
for _, module in ipairs(zigzag_modules) do
    if enabled[module.name] then
        for _, name in ipairs(module.packages or {}) do
            required[name] = true
        end
    end
end
for name in pairs(required) do
    local conf = {configs = package_configs[name]}
    if system_packages[name] then
        conf.system = true
    elseif not is_plat("macosx") then
        conf.system = false  -- a build machine's own libraries must not end up in a release
    end
    local version = package_versions[name]
    add_requires(version and (name .. " " .. version) or name, conf)
end
add_requireconfs("imgui.libsdl3", {override = true, system = not is_plat("macosx") and false or nil, configs = {shared = true}})
if is_plat("linux") then
    -- SDL opens the window system's libraries at run time and needs only their headers to build: the system's -dev
    -- packages (docs/building.md, "Linux").
    for _, name in ipairs({"libx11", "libxcb", "libxext", "libxcursor", "libxfixes", "libxi", "libxrandr", "libxrender", "libxss", "wayland"}) do
        add_requireconfs("libsdl3." .. name, "imgui.libsdl3." .. name, {override = true, system = true, configs = {shared = true}})
    end
end
if has_config("tests") then
    -- `main = true` gives unit_tests its main(); e2e_tests has its own.
    add_requires("gtest", {configs = {main = true}})
end

-- Output layout: out/<plat>-<arch>-<mode>/engine/  engine DLLs
--               out/<plat>-<arch>-<mode>/tools/   command line tools (zigzag_pack)
--               out/<plat>-<arch>-<mode>/tests/   engine tests
--               out/<plat>-<arch>-<mode>/game/    the example game, when example-game/ exists (example-game/xmake.lua)
-- Build intermediates stay in xmake's own build/<plat>/<arch>/<mode> layout.
local outdir = "$(projectdir)/out/$(plat)-$(arch)-$(mode)"
local enginedir = outdir .. "/engine"
local testdir = outdir .. "/tests"

-- ===========================================================================
-- ENGINE (src/engine/): every module is a shared library behind an interface. No game code, no executables.
-- ===========================================================================

-- What every shared library of the engine has in common.
rule("zigzag.shared")
    on_load(function (target)
        target:set("kind", "shared")
        target:add("defines", target:name():upper() .. "_BUILD")
        target:add("rpathdirs", "@loader_path", "@executable_path")
        if target:is_plat("windows") then
            target:set("prefixname", "")  -- core.dll; elsewhere libcore.dylib / libcore.so
        else
            target:add("cxflags", "-fvisibility=hidden")
        end
    end)
rule_end()

-- Static: CreateInterface registry (must be local to each module), CModule (dlopen), engine interfaces.
target("interface")
    set_kind("static")
    set_targetdir(enginedir)
    add_files("src/engine/interface/*.cpp")
    add_headerfiles("src/(engine/interface/*.hpp)")
    add_packages("glm", {public = true})
    if is_plat("linux") then
        add_cxflags("-fPIC")  -- goes into every module
        add_syslinks("dl", "pthread", {public = true})
    end

-- The foundation (src/engine/core): pure shared types and math. The one shared library that is LINKED by modules
-- and hosts instead of loaded; it has no interface.
target("core")
    add_rules("zigzag.shared")
    set_targetdir(enginedir)
    add_files("src/engine/core/**.cpp")
    add_headerfiles("src/(engine/core/**.hpp)")
    add_packages("glm", {public = true})

-- The host library: what every executable does the same way (services, modules by name, session transports, wiring of
-- the drawing modules). Static: log, threads, files and the module registry are bound per linked binary, so this code
-- must live inside the executable that uses it. Optional; no module links it.
target("host")
    set_kind("static")
    set_targetdir(enginedir)
    add_deps("interface", "core", {public = true})
    add_files("src/engine/host/*.cpp")
    add_headerfiles("src/(engine/host/*.hpp)")
    add_packages("glm", {public = true})
    if is_plat("linux") then
        add_cxflags("-fPIC")  -- a game may put its host code in a shared library
    end
target_end()

-- The modules of xmake/modules.lua. Each one exports CreateInterface; they do not link each other.
local module_names = {}
local module_rows = {}  -- a script function sees locals of this file, not its globals
for _, module in ipairs(zigzag_modules) do
    if enabled[module.name] then
        table.insert(module_names, module.name)
        table.insert(module_rows, {name = module.name, always = module.always, needs = module.needs})
        target(module.name)
            add_rules("zigzag.shared")
            set_targetdir(enginedir)
            add_deps("interface")
            if module.core then
                add_deps("core")
            end
            add_files("src/engine/" .. module.name .. "/**.cpp")
            add_headerfiles("src/engine/" .. module.name .. "/**.hpp", {install = false})
            if module.packages then
                add_packages(table.unpack(module.packages))
            end
            if is_plat("windows") and module.name == "network" then
                add_syslinks("ws2_32")
            end
            if module.configure then
                module.configure()
            end
        target_end()
    end
end

-- ===========================================================================
-- TOOLS (tools/): command line programs for building games. They use the engine like any host.
-- ===========================================================================

-- zigzag_pack: folders -> one pack file (docs/files.md). Runs from the build tree (../engine) and from an installed
-- package (bin/ next to lib/).
if has_config("tools") then
    target("zigzag_pack")
        set_kind("binary")
        set_targetdir(outdir .. "/tools")
        add_deps("core", "interface", "host")
        add_deps("log", "threads", "files", "compression", {inherit = false})
        add_files("tools/pack/*.cpp")
        add_rpathdirs("@loader_path/../engine", "@loader_path/../lib")
    target_end()
end

-- ===========================================================================
-- SDK: what `xmake install -o <folder>` adds to the libraries and headers so that any build tool can use them
-- (docs/sdk.md). `xmake sdk` makes the release archive.
-- ===========================================================================
target("sdk")
    set_kind("phony")
    add_deps("core", "interface", "host")
    add_deps(table.unpack(module_names))
    if has_config("tools") then
        add_deps("zigzag_pack")
    end
    on_install(function (target)
        import("sdk", {rootdir = path.join(os.projectdir(), "xmake", "scripts")})
        sdk.finish(target, module_rows, module_names)
    end)
target_end()

-- ===========================================================================
-- ENGINE TESTS (src/tests/): depend on the engine only.
-- ===========================================================================

-- GoogleTest. Run one suite with `xmake run unit_tests` / `xmake run e2e_tests`, or both with `xmake test`.
-- The run directory is the repo root, so assets/ (font, robot.glb) is found.
local function engine_test()
    set_kind("binary")
    set_targetdir(testdir)
    add_rpathdirs("@loader_path", "@executable_path", "@loader_path/../engine", "@executable_path/../engine")
    set_rundir("$(projectdir)")
    add_tests("default", {rundir = os.projectdir()})
    on_install(function () end)  -- never part of an installed engine
    if is_plat("windows") then
        add_ldflags("/subsystem:console", {force = true})  -- the linker cannot tell when main() is in gtest_main.lib
    end
end

if has_config("tests") then
    -- Unit tests: plain engine code (core.dll + the interface lib), no module is loaded. One file per subject.
    target("unit_tests")
        engine_test()
        add_deps("core", "interface")
        add_files("src/tests/unit/*.cpp")
        add_packages("gtest")
    target_end()
end

if has_config("tests") and has_config("tools") and full then
    -- End-to-end tests: load the real engine DLLs from out/.../engine and use them through their interfaces, like a
    -- host. The modules are listed only so they are built first; nothing here links them.
    target("e2e_tests")
        engine_test()
        add_deps("core", "interface", "host")
        add_deps("zigzag_pack", {inherit = false})
        for _, name in ipairs(module_names) do
            add_deps(name, {inherit = false})
        end
        add_files("src/tests/e2e/*.cpp")
        -- libsdl3: platform_test.cpp and debugui_test.cpp post the events a keyboard, mouse or touch screen would send.
        -- imgui: debugui_test.cpp calls ImGui directly on debugui's context.
        -- nlohmann_json: profiler_test.cpp parses the exported trace.
        add_packages("gtest", "libsdl3", "glm", "imgui", "nlohmann_json")
    target_end()
end

-- ===========================================================================
-- EXAMPLE GAME (example-game/): uses the engine, is not part of it. Built only when the folder is there.
-- ===========================================================================
if has_config("example") and full and os.isdir(path.join(os.scriptdir(), "example-game")) then
    includes("example-game")
end
