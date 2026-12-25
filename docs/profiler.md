# Profiler (`profiler.dll`, `Profiler001`)

Where the CPU time of a frame goes: named scopes on every thread, counters, frame times, captures for Perfetto, a debug UI panel. Optional: a game loads it when it wants it, and a shipped game may leave it out. Interface and macros: `src/engine/interface/i_profiler.hpp`. Implementation: `src/engine/profiler/` (`profiler.cpp`: recording, frames, statistics; `trace.cpp`: export; `panel.cpp`: the panel).

## Turning it on

```cpp
zigzag::CHost host;
host.start({.engineDir = engineDir, .profiler = true});   // by hand: startProfiler(module, engineDir)
if (zigzag::IProfiler* profiler = host.profiler()) {      // nullptr: profiler.dll is not there
    profiler->bindVars(vars);         // profiler_enable, profiler_frames; or without variables:
    profiler->setRecording(true);     // it starts off
}
while (running) {
    ZIGZAG_PROFILE_FRAME();           // once per turn of the main loop, on the main thread, outside every scope
    host.pump();
    // ...
}
```

`startDrawing` with `debugui` adds the panel by itself; by hand: `profiler->attachDebugUI(debugUI)` after each `IDebugUI::initialize()`.

Without frame marks nothing is collected: the threads' buffers fill up and the rest is dropped. A dedicated server marks its ticks the same way.

## Recording (any module, the game, any thread)

```cpp
void CAi::update() {
    ZIGZAG_PROFILE_SCOPE("ai");                    // until the end of the block; scopes nest
    ZIGZAG_PROFILE_COUNTER("enemies", m_enemies.size());   // this frame's value: the last one set wins
    ZIGZAG_PROFILE_COUNT("path searches", 1);      // added up over the frame, from every thread
}
```

Names are string literals (anything else does not compile): only the pointer is stored.

**How code reaches it:** like the log. `ZIGZAG_EXPORT_MODULE()` exports `BindProfiler` from every module, and `CModule` hands the profiler to each of them. Unlike the other services it also reaches modules loaded **before** it (`threads.dll` always is), so it can be started at any time. No module links it. `core.dll` has no such export and records nothing.

**Cost:**

| State | A scope costs |
| --- | --- |
| `ZIGZAG_PROFILE_OFF` defined (`xmake f --cxxflags=-DZIGZAG_PROFILE_OFF`) | nothing: the macros are empty |
| No profiler loaded | one atomic load |
| Loaded, not recording | two atomic loads |
| Recording | two clock reads and one write into the thread's own ring buffer: no lock, no allocation |

A thread's buffer (about 260 KB) is made at its first scope and kept until the process ends; a new thread with the name of one that ended takes over its buffer. It holds 8192 events between two marks, and scopes nest 64 deep; what does not fit is counted in `ProfileFrame_t::dropped`. The frames kept take 32 bytes per event.

## Scopes the engine records

| Module | Scopes | Counters |
| --- | --- | --- |
| `threads` | `job`, `parallel for`, `main thread queue` | |
| `physics`, `physics2d` | `physics step`, `physics2d step` | |
| `graphics` | `gpu begin frame` (with vsync mostly waiting for the display), `gpu end frame` | `gpu draw calls`, `gpu uploaded bytes` |
| `render` | `render frame` > `render lights`, `render cull`, `render materials`, `render batches`, `render view` > `render shadow pass`, `render post effects` | `render draw calls`, `render triangles` |
| `render2d`, `draw2d` | `render2d frame`, `draw2d flush` | |

**CPU time only.** The render scopes are the time spent recording commands. SDL_GPU offers no timestamp queries; what a pass costs the GPU is measured another way, with `graphics_gpu_times 1` ([graphics.md](graphics.md), "GPU times"). While that is on, the CPU waits for every pass, so the scopes and frame times here mean nothing. Jolt is one scope: its own external profile hook needs a Jolt built with `JPH_EXTERNAL_PROFILE`, which the package is not.

## Results

All plain data, copied, main thread only:

- `frame(age)` → `ProfileFrame_t` (0 = the newest): length, counters, and per thread a tree of `ProfileNode_t` (name, parent, depth, count, total and self ms), parents before children. Runs of a scope at the same place are one node.
- `frameTimes(out)`: the lengths of the frames kept, oldest first.
- `stats()`: average, maximum, `low1Ms` (average of the slowest 1 % of the frames, at least one) and the same as frames per second.

A scope belongs to the frame it **ends** in: a job that runs over a frame mark shows up in the later frame, with its whole time. What ended inside a scope that is still open is listed at the top level.

`setRecording(false)` is also the pause: the frames stay and can be read; recording goes on after them, and the time in between is no frame.

## Captures

`saveCapture("profile.json")` writes every frame kept as Chrome trace JSON under files.dll's write root, in a job; `lastCapture()` tells how it went. `chromeTrace()` returns the same text at once. Open it in [ui.perfetto.dev](https://ui.perfetto.dev) or `chrome://tracing`: one track per thread, one for the frames, and one per counter.

## The panel

**Profiler** in the debug UI's Panels menu: Pause / Record, Capture (writes `profile_<frame>.json`), average / max / 1 % low, the frame time graph, the counters and the scope tree of each thread. While recording it shows a new frame four times per second; paused, a slider picks the frame. The module calls ImGui on debugui's context ([debugui.md](debugui.md)); it does not link debugui.

## Variables

| Name | Type | Default | |
| --- | --- | --- | --- |
| `profiler_enable` | bool | false | Record. `setRecording` and the panel's button set it too |
| `profiler_frames` | int | 240 | Frames kept, 2 to 5000. Archived |

## Tests

`src/tests/unit/profiler_test.cpp`, `profiler_off_test.cpp` (the macros: no profiler, not recording, compiled out), `src/tests/e2e/profiler_test.cpp` (trees, workers, counters, the frame ring, statistics, pausing, overflow, the trace, captures, variables, the physics scope), and the panel in `debugui_test.cpp`.
