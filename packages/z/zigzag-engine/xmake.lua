-- The engine as an xmake package. This repository and every SDK archive are xmake package repositories (docs/sdk.md):
--
--   add_repositories("zigzag https://github.com/hasirciogluhq/zigzag-engine.git")   -- builds from source
--   add_repositories("zigzag /path/to/zigzag-engine-1.0.0-linux-x86_64")            -- uses the binaries in the archive
--   add_requires("zigzag-engine", {configs = {preset = "3d", audio = false}})
package("zigzag-engine")
    set_homepage("https://github.com/hasirciogluhq/zigzag-engine")
    set_description("A game engine made of independent shared libraries behind versioned interfaces")
    set_license("Apache-2.0")

    local version = "1.0.0-rc.1" -- x-release-please-version
    local modules = {"vars", "compression", "crypto", "secrets", "network", "replication", "engine", "world", "map",
                     "animation", "physics", "physics2d", "assets", "audio", "particles", "visibility", "platform",
                     "graphics", "shadercompiler", "shaders", "text", "draw2d", "materials", "lighting", "postfx",
                     "render", "render2d", "gui", "debugui", "profiler"}

    -- In an unpacked SDK this file is <sdk>/packages/z/zigzag-engine/xmake.lua.
    local sdk = path.absolute(path.join(os.scriptdir(), "..", "..", ".."))
    local prebuilt = os.isfile(path.join(sdk, "share", "zigzag-engine", "modules.txt"))
    if prebuilt then
        set_sourcedir(sdk)
    else
        add_urls("https://github.com/hasirciogluhq/zigzag-engine.git")
        add_versions(version, "v" .. version)
    end

    add_configs("preset", {description = "Which modules are built", default = "full", type = "string", values = {"full", "3d", "2d", "server"}})
    for _, name in ipairs(modules) do
        add_configs(name, {description = "Build the " .. name .. " module (unset: the preset decides)", default = nil, type = "boolean"})
    end
    add_configs("shared", {description = "The modules are always shared libraries", default = true, type = "boolean", readonly = true})

    add_links("host", "interface", "core")
    if is_plat("linux") then
        add_syslinks("dl", "pthread")
    end

    on_load(function (package)
        -- std types cross module borders: the game must use the C++ runtime the modules use.
        if package:is_plat("windows") and package:has_runtime("MT", "MTd") then
            raise("zigzag-engine needs the DLL runtime: set_runtimes(is_mode(\"debug\") and \"MDd\" or \"MD\") in your xmake.lua")
        end
        package:addenv("PATH", "bin")
    end)

    on_install("windows|x64", "linux", "macosx", function (package)
        if os.isfile(path.join("share", "zigzag-engine", "modules.txt")) then
            os.cp("*", package:installdir())
            if package:is_plat("windows") and package:has_runtime("MDd") then
                os.cp("debug/*", package:installdir())
            end
            os.tryrm(package:installdir("debug"))
            return
        end
        local configs = {tests = false, example = false, preset = package:config("preset")}
        for _, name in ipairs(modules) do
            configs[name] = package:config(name)  -- nil: not passed on
        end
        if package:is_plat("windows") and package:has_runtime("MDd") then
            configs.mode = "debug"
        end
        import("package.tools.xmake").install(package, configs)
    end)

    on_test(function (package)
        assert(package:has_cxxtypes("zigzag::CHost", {includes = "engine/host/host.hpp", configs = {languages = "c++26"}}))
    end)
package_end()
