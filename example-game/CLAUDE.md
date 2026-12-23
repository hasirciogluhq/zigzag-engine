# Example game (for the zigzag engine)

A small online shooter that exists to try the engine by hand and to show how a game uses it. The engine (`../src/engine/`, rules in `../CLAUDE.md`, pages in `../docs/`) never depends on this folder. Engine rules about language, naming and style apply here too.

- Game code is in `namespace game`; engine symbols are written with `zigzag::`. Include root is `example-game/src` (`#include "shared/protocol.hpp"`); engine headers come from the root (`#include "engine/interface/i_physics.hpp"`).
- **The game never loads a module and never looks one up.** The hosts do (`src/host/`), and hand interfaces to `CGameServer` / `CGameClient` in a description struct.
- **Everything the two sides send each other goes through `engine.dll`** (`IEngineToServer` / `IEngineToClient`, `../docs/session.md`): inputs, replicated records, game messages, console lines. No sockets, no serialization library: the structs in `shared/protocol.hpp` travel as bytes.
- **Settings are variables** (`IVars`): `sv_*` on the server (`assets/config/server.cfg`), `cl_*` and `bind_*` on the client (`assets/config/client.cfg`, written on exit, not in git). `+name value` on the command line wins.
- Run directory is `example-game/`: `files.dll` mounts `example-game/assets/` first, then the engine's `../assets/` (shaders, font, `robot.glb`).

## Layout

```
xmake.lua          game_shared, game_server, game_client (static libs), game, dedicated_server (executables)
src/shared/        protocol.hpp (inputs, records, messages), shared.{hpp,cpp} (maps, movement, shared variables)
src/server/        game_server.{hpp,cpp} (session events, commands, publishing), server_rules.cpp (the simulation)
src/client/        game_client.{hpp,cpp} (session, input, prediction, camera), scene.cpp (3D frame), ui.cpp (HUD, menus)
src/host/          launch.{hpp,cpp} (command line), game_main.cpp, server_main.cpp; both use the engine's `host` library (`../docs/host.md`)
assets/            config/, models/
```

Keep the file count low: a new rule goes into the file of its side, not into a new file pair.

## Running

```
xmake build game dedicated_server
xmake run game                        # single player: the server runs in the process, loopback, test props on
xmake run game --listen               # the same, and others may join over the network
xmake run dedicated_server            # the server alone (no window, no GPU modules)
xmake run game --host=127.0.0.1       # join a server
xmake run game +sv_map moon +sv_bots 2 +cl_name ali
```

Keys (all `bind_*` variables): WASD, mouse, Space jump, Left Shift sprint, C crouch / slide, Tab scoreboard, Esc pause menu, `` ` `` developer UI (console, variables, the "Game" panel), V spectate next, T take over the watched bot, R back to the own character, F free camera.

## How it works

- **Server (`CGameServer`)** is authoritative. A tick: `beginTick` → session events → respawns → controllers (inputs → `movement::step` → weapon) → projectiles → deaths → props → `setState` for every record → `endTick`.
- **Entities** are `world.dll` entities. Pawn = a character, controller = a player or a bot (`IWorld::possess`, `setViewTarget`). What they are (health, score, input queue) lives in `CGameServer`'s maps keyed by entity. Spectate / take over / release are console lines the client sends (`serverCommand`) and the server judges.
- **Joining:** the connect data is the player name; the server accepts everybody. A suspended client's character stands still until it resumes or the grace period ends.
- **Replicated records** (`shared.cpp`, `componentDescs`): pawn (position and angles blended), projectile (extrapolated), prop (animation state only: clients play the clip), player (scoreboard row, own pawn, view target). The map and the movement numbers are **replicated variables** (`sv_map`, `sv_move_*`).
- **Prediction:** the client runs the same `movement::step` on its own physics world through `IPrediction`. The server applies a player's inputs only as they arrive (never invents one), acks the sequence and sends the pawn's `MoveState_t` back (`kChannelMove`); the engine replays on a mismatch and the client fades the difference out (`m_errorOffset`). Everyone else is drawn from `IEngineToClient::sample` (interpolated).
- **Movement** is a modern military shooter's: quick to start and stop, sprint forward only, slide out of a sprint (jump cancels it), little air control, lower jumps when repeated, speed lost on landing. No bunnyhop.
- **Bots** patrol, and fight players in sight with a reaction time, a slow fire rate and aim error (`sv_bot_*`). Fresh characters are protected for `sv_spawn_protection` seconds.
- **Drawing:** `scene.cpp` builds `DrawItem_t`s (sky, ground, boxes with visibility handles, pawns, skinned props with `IAnimator`, projectiles with a short-lived light each, particles) and name tags (`submitText`). The client opens the graphics frame: renderer → `gui` → `debugui`.
- **UI:** HUD, scoreboard and pause menu are `gui.dll` widgets built once in `ui.cpp`; the console is `debugui.dll`'s, with the game's commands defined on the client's `IVars`.

No lag compensation: hits are judged against the server's present.
