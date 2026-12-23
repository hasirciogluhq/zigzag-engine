# Variables and console (`vars.dll`, `VarsFactory001`)

Typed, validated settings ("console variables") and console commands. Interface: `src/engine/interface/i_vars.hpp` (`IVars`, created by `IVarsFactory::createVars`). Implementation: `src/engine/vars/`.

Engine modules define their own variables when they are handed an `IVars`; a game defines its own the same way. Nothing is global: a client and a server in one process each have their own set.

## Defining

```cpp
vars->define({.name = "game_gravity", .description = "metres per second squared", .defaultValue = 9.8f,
              .flags = zigzag::EVarFlags::kReplicated, .minimum = 0.0f, .maximum = 50.0f});
vars->define({.name = "game_mode", .defaultValue = std::string{"deathmatch"}, .choices = {"deathmatch", "race"}});
```

The default fixes the type: `bool`, `int`, `float` or `std::string`. Numbers may have a range, strings a list of choices. A value that does not fit is **refused** with a reason, never clamped silently. Defining the same variable again with the same type is fine (two modules sharing one set).

| Flag | Meaning |
| --- | --- |
| `kArchive` | written by `saveArchive()` when it differs from the default |
| `kReplicated` | the server's value is sent to clients and wins there |
| `kCheat` | config / launch / user may change it only while cheats are allowed |
| `kLatched` | a new value waits for `commitLatched()` (needs a restart or a map change) |
| `kReadOnly` | only code changes it, through the `kDefault` layer |

## Layers

A variable has one value per source; the highest one that is set wins:

`kDefault` < `kConfig` (settings file) < `kLaunch` (`+name value` on the command line) < `kUser` (console, menu, code) < `kServer` (forced by the server).

`info(name)` returns the value **and which layer it comes from**. `clear(name, source)` removes one layer so the next one shows through. Values that arrive before the definition (a config file read at startup, before the game defined its variables) are kept and applied when the variable is defined.

## Changes apply at commit

`set()` / `setString()` only record a request. `commit()` applies everything at once and calls the change callbacks (`onChange(name, fn, user)`, `""` = all). Call it at the start of a tick: a value never changes in the middle of one. `EngineToServer001` and `EngineToClient001` do this for you.

Reading: `getBool`, `getInt`, `getFloat`, `getString` (converted to the asked type; unknown name → `false` / `0` / `""`).

## Console

`execute(line)` runs a console line and returns the text to show:

- `name` shows a variable, `name value` sets it.
- `command args...` runs a command. `;` separates statements, `"double quotes"` keep spaces.
- Built in: `help [prefix]`, `reset <name>`, `profile [name]`.

A game adds commands with `defineCommand(name, description, fn, user)`. `complete(prefix)` gives names for tab completion; `list(prefix)` gives every `VarInfo_t` (description, type, range, choices, value, source), which is all a settings screen or a debug panel needs.

## Profiles

A named group of values set together: `defineProfile("lan", "...", {{"net_interp_delay", "0.05"}, ...})`, then `applyProfile("lan")` or `profile lan` in the console. `replication.dll` defines `lan`, `wan` and `bad`.

## Files and the command line

- `loadFile(path)` reads `name value` lines (`#` comments) into `kConfig`. `reloadChangedFiles()` re-reads files that changed on disk (hot reload).
- `saveArchive(path)` writes the `kArchive` variables that differ from their default.
- `applyLaunchArgs(args)` takes `+name value` pairs into `kLaunch`.

## Cheats

`setCheatsAllowed(false)` (the default) refuses changes to `kCheat` variables from config / launch / user and drops such values already set. In a session the replicated `sv_cheats` decides it on the server and on every client.

## Replicated variables

`serializeReplicated(onlyChanged)` on the server and `applyReplicated(bytes)` on the client carry `kReplicated` values as bytes; on the client they land in the `kServer` layer. The session module sends them on join and whenever they change.

## Variables the engine defines

| Module | Variables |
| --- | --- |
| `network` (after `INetwork::bindVars`) | `net_fake_lag_ms`, `net_fake_jitter_ms`, `net_fake_loss` |
| `replication` | `net_delta`, `net_max_packet_bytes`, `net_snapshot_history`, `net_interpolate`, `net_interp_delay`, `net_extrapolate_max`, `net_predict`, `net_predict_max_inputs` |
| `session` (server) | `sv_maxclients`, `sv_connect_timeout`, `sv_timeout`, `sv_reconnect_grace`, `sv_resume_auth`, `sv_snapshot_interval`, `sv_cheats`, `net_reliable_buffer`; commands `status`, `kick`, `say` |
| `profiler` (after `IProfiler::bindVars`) | `profiler_enable`, `profiler_frames` |
| `session` (client) | `cl_timeout`, `cl_reconnect`, `cl_reconnect_attempts`, `cl_reconnect_delay`, `net_reliable_buffer` |

Not done yet: an on-screen panel. `list()` has the data; drawing it (Dear ImGui) is still to be written.
