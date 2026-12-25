-- The build rule of a game: puts what the game needs at run time next to its executable. docs/building.md, "Shipping a
-- game". A package recipe installs this file into <installdir>/rules/, a game applies it to its executable:
--
--   add_rules("@zigzag-engine/game")
--   set_values("zigzag.assets", "assets")                 -- folders with the game's files; a later one wins
--   set_values("zigzag.exclude", "*.psd", "source/*")     -- optional: patterns that never ship
--   set_values("zigzag.files", "LICENSE.txt")             -- optional: copied as they are, outside the pack
--   set_values("zigzag.modules", "physics", "audio")      -- optional: only these modules and what they need
--
-- debug:        engine/ + `assets.mounts` (the asset folders themselves are mounted: hot reload) next to the executable
-- other modes:  build/dist/<target>-<plat>-<arch>/: executable, engine/, engine.pack, <target>.pack. Ship that folder.
-- mountGameFiles() (engine/host/game_files.hpp) mounts either one.
--
-- Any other package of the target that has share/zigzag-engine/addon.txt is an add-on: the shared libraries in its lib/
-- (Windows: bin/) are modules and go into engine/, its assets/ is mounted or packed after the engine's.
rule("game")
    on_config(function (target)
        target:add("rpathdirs", "@executable_path/engine")
    end)

    after_build(function (target)
        import("core.project.config")
        import("core.project.depend")
        import("utils.binary.rpath")

        local package = assert(target:pkg("zigzag-engine"), "rule game: %s needs add_packages(\"zigzag-engine\")", target:name())
        local installdir = package:installdir()
        local loose = config.mode() == "debug"
        local outdir = loose and target:targetdir() or path.join(config.builddir(), "dist", format("%s-%s-%s", target:name(), target:plat(), target:arch()))
        local enginedir = path.join(outdir, "engine")

        local addons = {}
        for _, other in ipairs(target:orderpkgs()) do
            if other:name() ~= "zigzag-engine" and os.isfile(path.join(other:installdir(), "share", "zigzag-engine", "addon.txt")) then
                table.insert(addons, other:installdir())
            end
        end
        local function modulesOf(folder)
            return table.join(os.files(path.join(folder, "lib", "*.dylib")), os.files(path.join(folder, "lib", "*.so")),
                              os.files(path.join(folder, "lib", "*.so.*")), os.files(path.join(folder, "bin", "*.dll")))
        end

        local function absolute(value)
            return path.absolute(value, target:scriptdir())
        end
        local assets = {}
        for _, folder in ipairs(table.wrap(target:values("zigzag.assets") or "assets")) do
            assert(os.isdir(absolute(folder)), "rule game: no asset folder %s", absolute(folder))
            table.insert(assets, absolute(folder))
        end
        local engineassets = {path.join(installdir, "assets")}
        for _, addon in ipairs(addons) do
            if os.isdir(path.join(addon, "assets")) then
                table.insert(engineassets, path.join(addon, "assets"))
            end
        end

        -- macOS: the libraries a binary takes from outside the system (Homebrew) are copied into engine/ and the binary
        -- is pointed at the copies, so the folder runs on a machine without them. `original`: where the binary was built.
        local function bundle(binary, original, prefix)
            local changes = {}
            for line in os.iorunv("otool", {"-L", binary}):gmatch("[^\n]+") do
                local name = line:match("^%s+(.-) %(compatibility")
                local filename = name and path.filename(name)
                if name and filename ~= path.filename(binary) and not name:startswith("/usr/lib/") and not name:startswith("/System/") then
                    local source = name:startswith("@") and path.join(path.directory(original), filename) or name
                    local copy = path.join(enginedir, filename)
                    if not os.isfile(copy) and os.isfile(source) then
                        os.cp(source, copy)
                        os.runv("chmod", {"u+w", copy})
                        bundle(copy, os.iorunv("realpath", {source}):trim(), "@loader_path/")
                    end
                    if os.isfile(copy) then
                        table.join2(changes, {"-change", name, prefix .. filename})
                    end
                end
            end
            if #changes > 0 then
                os.runv("install_name_tool", table.join(changes, binary))
            end
            for _, dir in ipairs(rpath.list(binary, {plat = target:plat(), arch = target:arch()}) or {}) do
                if not dir:startswith("@") then  -- a folder of the build machine
                    os.runv("install_name_tool", {"-delete_rpath", dir, binary})
                end
            end
            os.runv("codesign", {"--force", "--sign", "-", binary})
        end

        -- The engine modules (all, or those of "zigzag.modules" with what they need) and the libraries they load.
        local modules = modulesOf(installdir)
        local wanted = table.wrap(target:values("zigzag.modules"))
        if #wanted > 0 then
            local rows, keep = {}, {}
            for _, row in ipairs(io.load(path.join(installdir, "share", "zigzag-engine", "modules.txt"))) do
                rows[row.name] = row
            end
            local function add(name)
                assert(rows[name], "rule game: the package has no module %s", name)
                if not keep[name] then
                    keep[name] = true
                    for _, need in ipairs(rows[name].needs or {}) do
                        add(need)
                    end
                end
            end
            for name, row in pairs(rows) do
                if row.always or name == "compression" then  -- compression: the packs are read with it
                    add(name)
                end
            end
            for _, name in ipairs(wanted) do
                add(name)
            end
            table.remove_if(modules, function (_, file)
                local name = path.filename(file):gsub("%.dll$", ""):gsub("%.dylib$", ""):gsub("%.so.*$", ""):gsub("^lib", "")
                return rows[name] and not keep[name]
            end)
        end
        for _, addon in ipairs(addons) do
            table.join2(modules, modulesOf(addon))
        end
        depend.on_changed(function ()
            os.tryrm(enginedir)
            os.mkdir(enginedir)
            for _, module in ipairs(modules) do
                os.cp(module, enginedir)
            end
            if not loose and target:is_plat("macosx") then
                for _, module in ipairs(modules) do
                    bundle(path.join(enginedir, path.filename(module)), module, "@loader_path/")
                end
            end
        end, {dependfile = target:dependfile(enginedir), files = modules, values = table.join(installdir, outdir, modules), changed = not os.isdir(enginedir)})

        if target:is_plat("windows") then
            os.cp(path.join(installdir, "bin", "core.dll"), outdir)  -- linked: Windows looks for it next to the executable
        end
        -- The game's own modules (rule "module") are loaded by CHost like the engine's.
        for _, dep in ipairs(target:orderdeps()) do
            if dep:values("zigzag.module") then
                os.cp(dep:targetfile(), enginedir)
            end
        end

        for _, file in ipairs(table.wrap(target:values("zigzag.files"))) do
            os.cp(absolute(file), outdir)
        end

        if loose then
            local folders = table.join(engineassets, assets)
            io.writefile(path.join(outdir, "assets.mounts"), table.concat(folders, "\n") .. "\n")
            return
        end

        -- The executable and the shared libraries of the game itself.
        os.cp(target:targetfile(), outdir)
        for _, dep in ipairs(target:orderdeps()) do
            if dep:is_shared() and not dep:values("zigzag.module") then
                os.cp(dep:targetfile(), outdir)
            end
        end
        if target:is_plat("macosx") then
            bundle(path.join(outdir, target:filename()), target:targetfile(), "@executable_path/engine/")
        end

        -- The packs: each one only again when one of its files changed.
        local tool = path.join(installdir, "bin", is_host("windows") and "zigzag_pack.exe" or "zigzag_pack")
        local packs = {}
        local function pack(name, folders)
            local output = path.join(outdir, name .. ".pack")
            local args = table.join("build", output, folders, "--exclude", ".DS_Store", "--exclude", "Thumbs.db")
            for _, pattern in ipairs(table.wrap(target:values("zigzag.exclude"))) do
                table.join2(args, "--exclude", pattern)
            end
            local files = {}
            for _, folder in ipairs(folders) do
                table.join2(files, os.files(path.join(folder, "**")))
            end
            packs[path.filename(output)] = true
            depend.on_changed(function ()
                os.vrunv(tool, args)
            end, {dependfile = target:dependfile(output), files = files, values = table.join(args, files), changed = not os.isfile(output)})
        end
        assert(target:name() ~= "engine", "rule game: the name engine.pack is taken, rename the target")
        pack("engine", engineassets)
        pack(target:name(), assets)
        for _, file in ipairs(os.files(path.join(outdir, "*.pack"))) do
            if not packs[path.filename(file)] then
                os.rm(file)  -- of an earlier build
            end
        end
        cprint("${green}shipped folder:${clear} %s", outdir)
    end)

    -- xmake's own run puts the engine's lib folder into DYLD_LIBRARY_PATH: macOS then loads our libcompression.dylib
    -- instead of the system's and AppKit crashes when a window opens. The rpath already finds everything.
    on_run(function (target)
        import("core.base.option")
        import("core.project.config")
        local program = target:targetfile()
        local rundir = target:rundir()
        if config.mode() ~= "debug" then
            rundir = path.join(config.builddir(), "dist", format("%s-%s-%s", target:name(), target:plat(), target:arch()))
            program = path.join(rundir, target:filename())
        end
        program = path.absolute(program)
        local arguments = table.wrap(option.get("arguments"))
        if is_host("macosx") then
            arguments = table.join("-u", "DYLD_LIBRARY_PATH", program, arguments)
            program = "/usr/bin/env"
        end
        os.execv(program, arguments, {curdir = rundir})
    end)
rule_end()
