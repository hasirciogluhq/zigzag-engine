# Gameplay helpers

Small engine-level pieces a game builds on. None of them contains game rules.

## Pawn / Controller

Part of `world.dll` (`IWorld`: `makePawn`, `createController`, `possess`, `unpossess`, `setViewTarget`, ...). See [world.md](world.md).

## Settings and config files

Settings are variables: `vars.dll` reads config files (`IVars::loadFile`), see [vars.md](vars.md).

## Launch options (`engine/core/launch_options.hpp`)

`parseLaunchOptions(argc, argv)` → `LaunchOptions_t` or an error message:

`--tick-rate=N` (10–512, default `kDefaultTickRate` 64), `--host=`, `--port=` (default `kDefaultPort` 7777), `--log-level=`, `--log-cat=`, `--log-file=` (see [logging.md](logging.md)).

`tickDeltaFor(rate)` and `isValidTickRate(rate)` are in `core/types.hpp`.

## Meshes for tests and prototypes (`engine/core/primitives.hpp`)

`makeBoxMesh(name)` (unit cube around the origin) and `makePlaneMesh(name, halfExtent)` (on y=0, normal up).

## Particles (`particles.dll`, `Particles001`)

CPU simulation: `emit(origin, velocity, lifetime)`, `update(dt)` (gravity pulls them down), `count()`, `livePositions()` for drawing, `clear()`.

## Audio (`audio.dll`, `Audio001`)

miniaudio. `initialize()` returns false when there is no sound device; the caller carries on without sound. `playTone(frequencyHz, seconds, volume)` needs no file; `playFile("sounds/shot.wav")` plays a wav, mp3 or flac file read through `files.dll` ([files.md](files.md)), from a folder or a pack: the bytes are read on a worker and the sound starts at the next `IThreads::pumpMain()`, so the call never waits for the disk. A missing or broken file is logged and nothing plays. `playing()` is the number of sounds playing now.
