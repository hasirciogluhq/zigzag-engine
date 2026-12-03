# Platform (`platform.dll`, `Platform001`)

The window, displays, the event pump, every input device, clipboard, dialogs and system information, on SDL3. Interface: `src/engine/interface/i_platform.hpp` (`IPlatform`). Implementation: `src/engine/platform/` (`CPlatform`, one class in four files: `platform_window.cpp`, `platform_events.cpp`, `platform_input.cpp`, `platform_system.cpp`).

It is the single access point to SDL on this side: engine and user code never include SDL. The same calls work on Windows, macOS, Linux, Android and iOS. Where a system has no such thing (window position on a phone, sensors on a desktop) the call does nothing or returns an empty value.

**Units:** "points" are window coordinates, "pixels" are drawable coordinates (`pixels = points * pixelDensity()`). Mouse and touch positions, `drawableSize()` and `safeArea()` are in pixels. Call everything from the main thread.

## Lifecycle

`initialize()` starts SDL (video, gamepads, sensors); `createWindow` calls it when needed. Call it yourself to ask about displays or the system before a window exists. `shutdown()` closes the window and SDL.

## Window

There is one main window.

```cpp
platform->createWindow({.title = "my game", .width = 1280, .height = 720, .resizable = true});
```

`WindowDesc_t`: `title`, `width` / `height` (points; ignored on phones, where the window is the whole screen), `mode`, `display`, `resizable`, `decorated`, `highPixelDensity`, `hidden`, `maximized`, `alwaysOnTop`, `minimumSize`.

| Group | Calls |
| --- | --- |
| Size and place | `windowSize`, `drawableSize`, `pixelDensity`, `displayScale`, `safeArea`, `setWindowSize`, `setMinimumSize`, `windowPosition`, `setWindowPosition` |
| Mode | `windowMode`, `setWindowMode(EWindowMode, displayMode)` |
| Look | `setTitle`, `setIcon` (RGBA8), `setOpacity`, `setDecorated`, `setResizable`, `setAlwaysOnTop` |
| State | `showWindow`, `hideWindow`, `minimizeWindow`, `maximizeWindow`, `restoreWindow`, `raiseWindow`, `flashWindow`, `windowFocused`, `windowMinimized`, `windowVisible` |
| For other modules | `nativeWindow()` (`SDL_Window*` as an opaque pointer) for `GraphicsDesc_t::window` and the debug UI |

`EWindowMode`: `kWindowed`, `kBorderless` (whole screen at the desktop resolution, no mode switch), `kFullscreen` (exclusive; pass one of `displayModes()`, or nothing for the mode nearest to the desktop's).

`safeArea()` is the part of the drawable not covered by a notch, rounded corners or system bars. Put UI inside it on phones.

## Displays

`displays()` lists them (`DisplayInfo_t`: name, bounds, usable bounds, content scale, desktop mode, orientation, primary); index 0 is the primary one. `displayModes(index)` lists exclusive fullscreen modes. `windowDisplay()` says which one the window is on. `setAllowedOrientations(landscape, portrait)` is for phones and is called before `createWindow`.

## Events

`pollEvents()` once per frame returns `PlatformEvents_t`:

| Fields | Meaning |
| --- | --- |
| `quit` | The window was closed or the system asked the app to end |
| `resized`, `focusGained`, `focusLost`, `minimized`, `restored`, `displayChanged` | Window |
| `enteredBackground`, `enteredForeground`, `lowMemory`, `themeChanged`, `gamepadsChanged` | App and system |
| `mouseDeltaX`, `mouseDeltaY`, `wheel` | Mouse motion as the device reports it, wheel steps |
| `text` | UTF-8 typed while text input is active |
| `touches` | Finger events of this frame (`TouchEvent_t`: phase, point, delta) |
| `droppedFiles` | Files dragged onto the window |
| `dialogClosed`, `dialogFiles` | Answer of `showFileDialog` |

Two hooks:

- `setEventHook(fn, user)` is called for every raw `SDL_Event` inside `pollEvents`. It feeds Dear ImGui inside `debugui.dll`, which sets the hook itself ([debugui.md](debugui.md)). There is one hook; the player GUI does not need it (`gui::feedInput` reads `IPlatform` state, [gui.md](gui.md)).
- `setLifecycleHook(fn, user)` is called **immediately** for `EAppEvent::kEnteringBackground`, `kEnteredForeground`, `kLowMemory`, `kTerminating`. Phones may freeze the app before the next frame, so save state in the hook, not after `pollEvents`.

## Keys and buttons by name

For a rebindable input system: game code stores names, not key codes.

- Keyboard: SDL key names (`"W"`, `"Space"`, `"Left Shift"`, `` "`" ``, `"F1"`).
- Mouse: `"Mouse1"` (left), `"Mouse2"` (right), `"Mouse3"` (middle), `"Mouse4"`, `"Mouse5"`.
- First gamepad: `"Gamepad "` + SDL button name (`"Gamepad a"`, `"Gamepad leftshoulder"`, `"Gamepad dpup"`, `"Gamepad start"`).

`keyDownByName` (held), `keyPressedByName` and `keyReleasedByName` (edges during the last `pollEvents`; key repeat is not a press). Unknown names are simply never down.

## Text, mouse, gamepads, touch, sensors

- **Text:** `startTextInput` / `stopTextInput` (also opens the on-screen keyboard on phones), `textInputActive`, `screenKeyboardShown`. The typed text arrives in `PlatformEvents_t::text`.
- **Mouse:** `mousePosition`, `warpMouse`, `setRelativeMouse` (cursor hidden and locked, only deltas: first-person camera), `relativeMouse`, `setMouseGrab`, `setCursorVisible`, `setCursor(ECursor)`.
- **Gamepads:** `gamepads()` (ids, in the order they were plugged in), `gamepadName`, `gamepadButton(id, EGamepadButton)`, `gamepadAxis(id, EGamepadAxis)` (sticks -1..1, triggers 0..1), `rumbleGamepad(id, low, high, seconds)`. They are opened and closed as they are plugged in and removed.
- **Touch:** `touches()` is every finger on the screen right now; the per-frame events are in `PlatformEvents_t::touches`.
- **Sensors:** `accelerometer()` (m/s², includes gravity) and `gyroscope()` (rad/s); empty when the device has none.

## Clipboard, system, dialogs

- `clipboardText`, `setClipboardText`.
- `platform()` / `platformName()`, `isMobile`, `isTablet`, `systemTheme`, `preferredLocales` (`"tr-TR"`), `powerInfo`, `cpuCount`, `systemRamMb`, `ticksNs`.
- `basePath()` is the application's read-only folder; `prefPath(organization, application)` is the per-user writable folder for saves and settings (created if missing).
- `setScreenSaverEnabled(false)` keeps the screen on; `openUrl` opens the browser.
- `showMessageBox(kind, title, text)` blocks until closed. `showFileDialog(kind, filterName, filterPattern)` does not block: the answer arrives in a later `pollEvents` (`dialogClosed`, `dialogFiles`; empty list = cancelled).

## What is not here

SDL's audio, threads, file IO, camera, pen and tray APIs are not exposed: audio is `audio.dll`, and the rest has had no user yet. Add them to `IPlatform` (or a new module) when something needs them.
