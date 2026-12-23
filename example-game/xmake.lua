-- Example game: uses the engine (../src/engine), is not part of it. Included by the root xmake.lua when this folder exists.
-- Include root for game code is example-game/src:  #include "shared/protocol.hpp"  #include "client/game_client.hpp"
-- Engine headers come from the root include dir:    #include "engine/interface/i_physics.hpp"
add_includedirs("src")

-- out/<plat>-<arch>-<mode>/game/: the two executables. The engine modules are next door in ../engine.
local gamedir = "$(projectdir)/out/$(plat)-$(arch)-$(mode)/game"
-- Files are found from the run directory upward: example-game/assets first, then the engine's assets/.
local rundir = "$(projectdir)/example-game"

-- The engine modules the executables load at run time: listed so they are built first; nothing links them.
local server_modules = {"log", "threads", "files", "network", "vars", "replication", "engine", "physics", "world"}
local client_modules = {"platform", "graphics", "shadercompiler", "shaders", "materials", "lighting", "postfx", "visibility",
                        "text", "render", "draw2d", "gui", "debugui", "assets", "animation", "particles", "audio",
                        "crypto", "compression"}

local function game_binary(modules)
    set_kind("binary")
    set_targetdir(gamedir)
    add_rpathdirs("@loader_path", "@executable_path", "@loader_path/../engine", "@executable_path/../engine")
    set_rundir(rundir)
    for _, list in ipairs(modules) do
        add_deps(table.unpack(list), {inherit = false})
    end
end

-- Rules both sides run (maps, movement) and everything they send each other (protocol.hpp).
target("game_shared")
    set_kind("static")
    add_deps("core", "interface", {public = true})
    add_files("src/shared/*.cpp")
    add_headerfiles("src/shared/*.hpp")
    add_packages("glm", {public = true})

-- The authoritative game: every rule.
target("game_server")
    set_kind("static")
    add_deps("game_shared", {public = true})
    add_files("src/server/*.cpp")
    add_headerfiles("src/server/*.hpp")

-- The player's side: input, prediction, drawing, HUD. imgui: the same package debugui.dll uses (its "Game" panel).
target("game_client")
    set_kind("static")
    add_deps("game_shared", {public = true})
    add_files("src/client/*.cpp")
    add_headerfiles("src/client/*.hpp")
    add_packages("imgui", {public = true})

-- The player's executable: single player (server inside, loopback), listen server, or a client of another server.
target("game")
    game_binary({server_modules, client_modules})
    add_deps("game_client", "game_server", "host")
    add_files("src/host/launch.cpp","src/host/game_main.cpp")

-- The server alone: no window, no GPU.
target("dedicated_server")
    game_binary({server_modules})
    add_deps("game_server", "host")
    add_files("src/host/launch.cpp","src/host/server_main.cpp")
