-- The engine modules as data: xmake.lua makes an option, the package requirements and a target out of each row.
-- docs/building.md, "Choosing modules".
--
--   packages   third-party libraries the module links
--   needs      modules it does not work without: turned on with it, and it is left out when one of them is turned off
--   core       links core.dll
--   configure  anything else its target needs

zigzag_modules = {
    -- The shared services every host starts.
    {name = "log",            always = true, packages = {"spdlog"}},
    {name = "threads",        always = true},
    {name = "files",          always = true},

    {name = "vars"},
    {name = "compression",    packages = {"zstd", "lz4", "zlib", "brotli"}},
    {name = "crypto",         packages = {"libsodium"}},
    {name = "secrets",        packages = {"libsodium"}},
    {name = "network"},
    {name = "replication",    packages = {"glm"}},
    {name = "engine",         needs = {"network", "vars", "replication"}},

    {name = "world",          packages = {"entt", "glm"}},
    {name = "map",            packages = {"glm", "nlohmann_json"}},
    {name = "animation",      core = true, packages = {"glm"}},
    {name = "physics",        packages = {"joltphysics", "glm"}},
    {name = "physics2d",      packages = {"box2d", "glm"}},
    {name = "assets",         core = true, packages = {"assimp", "glm", "stb", "nlohmann_json"}},
    {name = "audio",          packages = {"miniaudio"}},
    {name = "particles",      packages = {"glm"}},
    {name = "visibility",     packages = {"glm"}},

    {name = "platform",       packages = {"libsdl3", "glm"}},
    {name = "graphics",       packages = {"libsdl3", "glm"}},
    -- glslang declares its HLSL calls only under ENABLE_HLSL; the package does not link the resource limits.
    {name = "shadercompiler", packages = {"glslang", "spirv-cross"}, configure = function ()
        add_defines("ENABLE_HLSL")
        add_links("glslang-default-resource-limits")
    end},
    {name = "shaders",        packages = {"glm"}},
    {name = "text",           packages = {"freetype", "harfbuzz", "sheenbidi", "glm"}},
    {name = "draw2d",         needs = {"graphics", "shaders"}, packages = {"glm"}},
    {name = "materials",      needs = {"graphics", "shaders"}, packages = {"glm", "nlohmann_json"}},
    {name = "lighting",       needs = {"graphics", "shaders"}, packages = {"glm"}},
    {name = "postfx",         needs = {"graphics", "shaders"}, packages = {"glm"}},
    {name = "render",         needs = {"materials", "lighting", "postfx", "visibility", "text"}, packages = {"glm"}},
    {name = "render2d",       core = true, needs = {"draw2d", "postfx", "visibility", "text"}, packages = {"glm"}},
    {name = "gui",            needs = {"draw2d", "text"}, packages = {"yoga", "glm", "nlohmann_json"}},
    {name = "debugui",        needs = {"platform", "draw2d", "text"}, packages = {"imgui", "libsdl3", "glm"}},
    {name = "profiler",       packages = {"imgui", "nlohmann_json"}},
}

-- What --preset turns on (plus what those need). "full" is every module.
zigzag_presets = {
    server = {"engine", "compression", "crypto", "secrets", "world", "map", "animation", "assets", "physics"},
    ["2d"] = {"platform", "render2d", "shadercompiler", "gui", "debugui", "profiler", "vars", "compression", "world", "map",
              "animation", "assets", "audio", "particles", "physics2d"},
    ["3d"] = {"platform", "render", "shadercompiler", "gui", "debugui", "profiler", "vars", "compression", "world", "map",
              "animation", "assets", "audio", "particles", "physics"},
}

option("preset")
    set_default("full")
    set_showmenu(true)
    set_category("engine modules")
    set_values("full", "3d", "2d", "server")
    set_description("Which modules are built; the options below add to it or take away")
option_end()

for _, module in ipairs(zigzag_modules) do
    if not module.always then
        option(module.name)
            set_default("auto")
            set_showmenu(true)
            set_category("engine modules")
            set_values("auto", "y", "n")
            set_description("Build the " .. module.name .. " module (auto: the preset decides)")
        option_end()
    end
end

-- true, false, or nil when the preset decides.
local function chosen(name)
    local value = get_config(name)
    if value == true or value == "y" or value == "yes" or value == "true" then
        return true
    elseif value == false or value == "n" or value == "no" or value == "false" then
        return false
    end
end

-- The set of modules this configuration builds: name -> true.
function zigzag_enabled_modules()
    local rows, wanted, enabled = {}, {}, {}
    for _, module in ipairs(zigzag_modules) do
        rows[module.name] = module
    end
    for _, name in ipairs(zigzag_presets[get_config("preset")] or {}) do
        wanted[name] = true
    end
    local function possible(name)
        for _, need in ipairs(rows[name].needs or {}) do
            if not possible(need) then
                return false
            end
        end
        return chosen(name) ~= false
    end
    local function enable(name)
        enabled[name] = true
        for _, need in ipairs(rows[name].needs or {}) do
            enable(need)
        end
    end
    local everything = zigzag_presets[get_config("preset")] == nil
    for _, module in ipairs(zigzag_modules) do
        local name = module.name
        if module.always or ((everything or wanted[name] or chosen(name)) and possible(name)) then
            enable(name)
        end
    end
    return enabled
end
