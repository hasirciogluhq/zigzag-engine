# Debug UI (`debugui.dll`, `DebugUI001`)

Dear ImGui adapted to the engine, for developer tools only: variables, a console, statistics, and panels any module or game adds. The player never sees it, and a shipped game may leave the module out. The player-facing GUI is a different module (`gui.dll`, see [plan.md](plan.md)). Interface: `src/engine/interface/i_debug_ui.hpp`. Implementation: `src/engine/debugui/` (`debug_ui.cpp`: context, input, drawing, panel registry, layout; `panels.cpp`: the built-in panels).

## How it fits

| Part | How |
| --- | --- |
| Input | ImGui's official SDL3 backend (`imgui_impl_sdl3`: key maps, IME, gamepads, cursors, clipboard), fed from `IPlatform::setEventHook`. `initialize()` sets the hook, `shutdown()` clears it. Nothing polls SDL ("Who owns SDL" in [architecture.md](architecture.md)). |
| Drawing | Through `IDraw2D`. `endFrame()` turns ImGui's draw data into one `Draw2DList_t` (16-bit indices become 32-bit, window points become target pixels through the command transform, clip rectangles become scissors) and submits it. The host flushes draw2d as usual. `imgui_impl_sdlgpu3` is not used: debugui never sees a GPU device. |
| Textures | ImGui 1.92's texture requests (`ImGuiBackendFlags_RendererHasTextures`): the font atlas is a draw2d texture (RGBA8, drawn with `EDraw2DMode::kColor`), created once, then updated in place as glyphs are added (`updateTexture` with the changed box), destroyed when ImGui drops it and at `shutdown()`. `ImGui::Image(draw2dTexture)` shows any draw2d texture. |
| Files | The layout goes through files.dll's write root; ImGui never writes files itself (`io.IniFilename = nullptr`). |
| Threads | The layout ImGui asks to save during play is written by a `threading::run` job. |

## Frame flow

```cpp
debugUI->initialize({.platform = platform, .draw2d = draw2d, .vars = vars, .log = log, .threads = threads});
// every frame, main thread:
platform->pollEvents();            // the hook feeds ImGui
debugUI->beginFrame(dt);
// ... any ImGui::* calls (after sharing the context, below) ...
debugUI->endFrame();               // menu bar + shown panels, then submit to draw2d
draw2d->flush(0, width, height);   // after the gui lists: the debug UI is drawn on top
// a key in the host:  debugUI->setVisible(!debugUI->visible());
debugUI->shutdown();               // saves the layout
```

`platform` (with a window) and `draw2d` are required; `vars`, `log` and `threads` are optional (the panels that need them say so). The UI starts hidden. While it is hidden, or while `debugui_enable` is off, ImGui gets no input, nothing is submitted, `wantsMouse()` / `wantsKeyboard()` are false and the mouse cursor is left alone. ImGui frames still run, so direct ImGui calls are always safe between `beginFrame` and `endFrame`.

`wantsMouse()` / `wantsKeyboard()`: when true, the game ignores that device this frame. With `gui.dll` too, the host asks the debug UI first.

The platform has one event hook. debugui takes it in `initialize()`; a host that needs the events too wraps the call.

## Calling ImGui from another module or the game

ImGui keeps its context and allocator in globals, and every module that links imgui has its own copy. Share debugui's once, before the first ImGui call:

```cpp
ImGui::SetCurrentContext(static_cast<ImGuiContext*>(debugUI->context()));
void* alloc; void* free; void* user;
debugUI->allocatorFunctions(&alloc, &free, &user);
ImGui::SetAllocatorFunctions(reinterpret_cast<ImGuiMemAllocFunc>(alloc), reinterpret_cast<ImGuiMemFreeFunc>(free), user);
```

The ImGui version must be the same package as debugui's. After `shutdown()` + `initialize()` the context is a new one: share it again.

## Panels

```cpp
void drawNetwork(void* user) { ImGui::Text("ping %d ms", static_cast<Net*>(user)->ping()); }
debugUI->registerPanel("Network", &drawNetwork, net);   // false: name taken
debugUI->setPanelShown("Network", true);                // also through the menu bar
debugUI->unregisterPanel("Network");
```

The function draws the inside of the window: debugui calls `ImGui::Begin(name, &open)` and `ImGui::End()` around it. The menu bar's **Panels** menu lists every panel with its show flag; **Layout** saves or loads the layout now. `shutdown()` forgets every panel: register again after the next `initialize()`.

Built in (registered by `initialize()` the same way, so debugui's core does not know them):

| Panel | Shows |
| --- | --- |
| Variables | Every variable of `IVars::list()`: filter box (focused when the panel opens; Tab goes to the first value), an editor by type (checkbox; slider when a range is set, else an input; combo when choices are set, else text applied on Enter), source layer, flags, description. Read-only variables, and cheat variables while cheats are off, cannot be edited. Edits go through `IVars::set(..., kUser)`; a refused one shows the reason. The host's `commit()` applies them. |
| Console | `IVars::execute` with scroll-back (last 1000 lines), history (Up / Down) and completion (Tab, `IVars::complete`: one match is completed, several are listed and their common start is filled in). |
| Log | Which levels a category writes (`ILog::enabled`) and a Flush button. `ILog` cannot read written lines back, so there is no line view: the lines are in the console and the log file. |
| Threads | `IThreads::stats()` and the hardware thread count. |
| Draw2D | ImGui's frame time and `IDraw2D::stats()` of the last flush. |

Later modules (network, session, shaders, the gui inspector) add their own panels with `registerPanel`.

## Layout

`debugui_layout.ini` under files.dll's write root holds ImGui's window positions, sizes and docking (`SaveIniSettingsToMemory` / `LoadIniSettingsFromMemory`) plus a `[DebugUI][Panels]` section with one `name=0/1` show flag per panel. `initialize()` loads it, `shutdown()` and `saveLayout()` write it, and when ImGui reports a change during play a job writes it. A show flag read for a panel that is not registered yet applies when it is registered. Without a write root nothing is saved.

## Variables

| Name | Type | Default | |
| --- | --- | --- | --- |
| `debugui_enable` | bool | true | The setting: off = no input, no drawing (a config can switch the debug UI off). `setVisible` is the runtime toggle on top of it. Archived. |
| `debugui_scale` | float | 1 | Font and spacing scale, 0.5 to 4. Applied at the next `beginFrame`. Archived. |

Both are defined on the `IVars` given to `initialize()`.

## Building

Target `debugui` (shared), packages `imgui` with the SDL3 backend (`configs = {sdl3 = true}`), `libsdl3`, `glm`. The ImGui package also ships `misc/cpp/imgui_stdlib` (`std::string` input fields), used by the panels. Docking is turned on when the package is the docking branch (`IMGUI_HAS_DOCK`).

## Tests

`src/tests/e2e/debugui_test.cpp` (needs a display: skipped without one). A hidden window, so the backend never replaces posted mouse positions with the real cursor; a recording `IDraw2D` instead of a GPU module. Covered: a frame with no panels draws only the menu bar; a registered panel is called and its text reaches the draw list; hidden or `debugui_enable` off submits nothing; input capture follows posted mouse and keyboard events; the Variables panel changes a variable (Tab, typed text, Enter as SDL events); the console executes a line; the layout round trip across `shutdown` / `initialize`; the font atlas texture is created once and destroyed at shutdown.
