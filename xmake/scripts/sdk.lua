-- Turns an installed engine (libraries, headers, tool) into an SDK for any build tool. docs/sdk.md.
import("core.project.project")
import("utils.binary.rpath")

-- What else lies in the SDK root: engine assets, the xmake package with its rules, CMake, pkg-config and MSBuild files.
local function copy_support_files(target, installdir)
    os.mkdir(path.join(installdir, "assets"))
    os.cp("assets/shaders", path.join(installdir, "assets"))
    os.cp("assets/fonts", path.join(installdir, "assets"))
    os.rm(path.join(installdir, "assets", "shaders", "test_*"))  -- test fixtures

    os.mkdir(path.join(installdir, "rules"))
    os.cp("xmake/rules/*.lua", path.join(installdir, "rules"))
    os.cp("packages", installdir)
    os.cp("LICENSE", installdir)
    -- The license texts of the libraries inside the modules must travel with the binaries.
    os.mkdir(path.join(installdir, "share", "zigzag-engine"))
    os.cp("sdk/licenses", path.join(installdir, "share", "zigzag-engine"))

    local version = project.version()
    local cmakedir = path.join(installdir, "lib", "cmake", "zigzag-engine")
    os.mkdir(cmakedir)
    os.cp("sdk/zigzag-engine-config.cmake", cmakedir)
    local text = io.readfile("sdk/zigzag-engine-config-version.cmake.in"):gsub("@VERSION@", version)
    io.writefile(path.join(cmakedir, "zigzag-engine-config-version.cmake"), text)

    if target:is_plat("windows") then
        os.mkdir(path.join(installdir, "msbuild"))
        os.cp("sdk/zigzag-engine.props", path.join(installdir, "msbuild"))
    else
        text = io.readfile("sdk/zigzag-engine.pc.in"):gsub("@VERSION@", version)
        text = text:gsub("@SYSLIBS@", target:is_plat("linux") and "-ldl -lpthread" or "")
        os.mkdir(path.join(installdir, "lib", "pkgconfig"))
        io.writefile(path.join(installdir, "lib", "pkgconfig", "zigzag-engine.pc"), text)
    end
end

-- Which modules are here and what each one needs, for the xmake rules (.txt) and for CMake.
local function write_module_list(installdir, rows, names)
    local list = {}
    local lines = {"set(ZIGZAG_ENGINE_MODULES " .. table.concat(names, " ") .. ")"}
    for _, row in ipairs(rows) do
        if table.contains(names, row.name) then
            table.insert(list, {name = row.name, always = row.always, needs = row.needs})
            table.insert(lines, format("set(_zigzag_needs_%s %s)", row.name, table.concat(row.needs or {}, " ")))
            if row.always then
                table.insert(lines, format("list(APPEND _zigzag_always %s)", row.name))
            end
        end
    end
    io.save(path.join(installdir, "share", "zigzag-engine", "modules.txt"), list)
    io.writefile(path.join(installdir, "lib", "cmake", "zigzag-engine", "zigzag-engine-modules.cmake"), table.concat(lines, "\n") .. "\n")
end

-- glm is in the engine's headers, the shared third-party libraries (SDL3) are loaded by the modules.
local function copy_packages(target, installdir)
    local seen = {}
    for _, dep in ipairs(target:orderdeps()) do
        for _, pkg in ipairs(dep:orderpkgs()) do
            local root = pkg:installdir()
            if not seen[pkg:name()] and root and os.isdir(root) then
                seen[pkg:name()] = true
                if pkg:name() == "glm" then
                    os.mkdir(path.join(installdir, "include"))
                    os.cp(path.join(root, "include", "glm"), path.join(installdir, "include"))
                end
                if target:is_plat("windows") then
                    os.trycp(path.join(root, "bin", "*.dll"), path.join(installdir, "bin"))
                else
                    -- One real file under the name the modules ask for (libSDL3.so.0), no symbolic links.
                    for _, file in ipairs(os.files(path.join(root, "lib", "*.so.*"))) do
                        local filename = path.filename(file)
                        if filename:match("%.so%.%d+$") then
                            os.rm(path.join(installdir, "lib", filename:match("^(.-%.so)") .. "*"))
                            io.writefile(path.join(installdir, "lib", filename), io.readfile(file, {encoding = "binary"}), {encoding = "binary"})
                        end
                    end
                end
            end
        end
    end
end

-- Only paths relative to the binary itself: the SDK runs wherever it is unpacked.
local function fix_rpaths(target, installdir)
    if target:is_plat("windows") then
        return
    end
    local opt = {plat = target:plat(), arch = target:arch()}
    local origin = target:is_plat("macosx") and "@loader_path" or "$ORIGIN"
    local binaries = table.join(os.files(path.join(installdir, "lib", target:is_plat("macosx") and "*.dylib" or "*.so")),
                                os.files(path.join(installdir, "bin", "zigzag_pack")))
    for _, binary in ipairs(binaries) do
        for _, dir in ipairs(rpath.list(binary, opt) or {}) do
            if path.is_absolute(dir) then
                rpath.remove(binary, dir, opt)
            end
        end
        local wanted = path.filename(binary) == "zigzag_pack" and origin .. "/../lib" or origin
        if not table.contains(rpath.list(binary, opt) or {}, wanted) then
            rpath.insert(binary, wanted, opt)
        end
        if target:is_plat("macosx") then
            os.runv("codesign", {"--force", "--sign", "-", binary})
        end
    end
end

-- Import libraries of modules that are loaded, never linked: only core is linked.
local function drop_import_libraries(target, installdir, names)
    if target:is_plat("windows") then
        for _, name in ipairs(names) do
            os.tryrm(path.join(installdir, "lib", name .. ".lib"))
        end
    end
end

function finish(target, rows, names)
    local installdir = target:installdir()
    copy_support_files(target, installdir)
    write_module_list(installdir, rows, names)
    copy_packages(target, installdir)
    fix_rpaths(target, installdir)
    drop_import_libraries(target, installdir, names)
end
