-- `xmake sdk`: builds the engine in its own configuration and packs it into one archive for any build tool. docs/sdk.md.
task("sdk")
    set_category("plugin")
    on_run(function ()
        import("core.base.option")
        import("core.project.config")
        import("core.project.project")
        import("utils.archive")

        config.load()
        local plat = config.plat() or os.host()
        local arch = config.arch() or os.arch()
        local outputdir = path.absolute(option.get("outputdir") or "dist")
        local name = format("zigzag-engine-%s-%s-%s", project.version(), plat, arch)
        local root = path.join(outputdir, name)

        -- Its own configuration folder: the one you develop with is left alone.
        local envs = {XMAKE_CONFIGDIR = path.join(os.projectdir(), "build", "sdk")}
        local function run(action, ...)
            -- -P: a checkout inside another xmake project (a worktree, a submodule) is still this project.
            os.vexecv(os.programfile(), {action, "-P", os.projectdir(), ...}, {envs = envs})
        end
        local function install(mode, installdir)
            local configure = {"f", "-y", "-p", plat, "-a", arch, "-m", mode, "--tests=n", "--example=n"}
            table.join2(configure, option.get("configs") or {})
            run(table.unpack(configure))
            run("build", "-y", "sdk")
            run("install", "-y", "-o", installdir)
        end

        os.tryrm(root)
        install("release", root)
        if plat == "windows" and not option.get("release-only") then
            -- A debug program cannot link release libraries there (another C++ runtime): both are in the archive.
            local debugdir = path.join(root, "debug")
            install("debug", debugdir)
            for _, item in ipairs(os.filedirs(path.join(debugdir, "*"))) do
                if path.filename(item) ~= "bin" and path.filename(item) ~= "lib" then
                    os.rm(item)
                end
            end
            os.tryrm(path.join(debugdir, "lib", "cmake"))
        end

        local archivefile = path.join(outputdir, name .. (plat == "windows" and ".zip" or ".tar.gz"))
        os.tryrm(archivefile)
        archive.archive(archivefile, name, {curdir = outputdir, recurse = true})
        io.writefile(archivefile .. ".sha256", hash.sha256(archivefile) .. "  " .. path.filename(archivefile) .. "\n",
            {encoding = "binary"})  -- no \r\n on Windows: shasum would look for a file named "...zip\r"
        cprint("${green}sdk:${clear} %s", archivefile)
    end)
    set_menu {
        usage = "xmake sdk [options] [configs]",
        description = "Build the engine and pack it for any build tool (docs/sdk.md).",
        options = {
            {'o', "outputdir",    "kv", nil, "Where the folder and the archive go. (default: dist)"},
            {nil, "release-only", "k",  nil, "Windows: leave out the debug libraries."},
            {},
            {nil, "configs",      "vs", nil, "Passed on to xmake f after a --, e.g. xmake sdk -- --preset=server --audio=y"},
        }
    }
task_end()
