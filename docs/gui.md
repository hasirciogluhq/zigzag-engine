# Retained GUI (`gui.dll`, `Gui001`)

The engine's own player-facing GUI: menus, HUD, inventories, settings screens. The game builds a tree of widgets once and changes it; the module lays it out (flexbox through Yoga), routes input, keeps the events the game polls and hands one `Draw2DList_t` per screen to `draw2d`. Nothing is rebuilt per frame: a frame that changes nothing does no layout and submits the stored list again.

Interface: `src/engine/interface/i_gui.hpp`. Implementation: `src/engine/gui/` (`gui_tree.cpp` tree, roots, styles; `gui_layout.cpp` Yoga; `gui_input.cpp` hit testing, routing, focus, events; `gui_widgets.cpp` the widget types, lists, tooltips, text editing, `update`; `gui_draw.cpp` lists, transforms and the glyph atlas; `gui_animation.cpp` transitions and keyframes; `gui_binding.cpp` models, bindings, localization; `gui_files.cpp` screen files, style sheets, hot reload, `describe`). One class, `CGui`, holds the tree, styles, layout, widgets, input and drawing; it owns three parts with private state, `CGuiAnimations`, `CGuiBindings` and `CGuiFiles`, which get the `CGui&` per call and keep no pointer back (all in `gui.hpp`). Yoga and nlohmann/json never leave the module. Text goes through `text.dll` (`IText`), files through `files.dll` (`files::readText` in a `threading::runThen` job, `IFiles::watch` for hot reload); the debug UI is a different module (`debugui`).

Status: core, input, containers, text entry, motion and data, files, themes, localization, navigation, drag and drop, world-space roots, inspector. What is thinner than a browser is under [Limits](#limits).

## Building a screen

```cpp
IGui* gui = /* module "gui", kGuiInterface */;
gui->initialize({.draw2d = draw2d, .text = text, .vars = vars, .platform = platform, .defaultFamily = family});
gui->registerFamily("title", titleFamily);  // names styles can use in fontFamily

const WidgetId_t root = gui->createRoot({.name = "pause", .size = {1920, 1080}, .designSize = {1280, 720}, .priority = 10});

gui->defineClass("menu", {.padding = gui::edges(gui::dp(24)), .gap = gui::dp(12), .background = gui::colorVar("panel")});
gui->defineClass("menu-button", {.width = gui::dp(240)});
gui->defineClass("menu-button", {.background = gui::colorVar("accent")}, EGuiState::kHover);
gui->setThemeColor("panel", packColor(20, 22, 28, 230));
gui->setThemeColor("accent", packColor(60, 120, 220));

const WidgetId_t menu = gui->create(EWidget::kPanel, root);
gui->addClass(menu, "menu");
const WidgetId_t resume = gui->create(EWidget::kButton, menu);
gui->addClass(resume, "menu-button");
gui->setText(resume, "Devam et");
gui->setName(resume, "resume");

// every frame (main thread):
//   host translates platform input -> gui->pointerMove / pointerButton / wheel / key / textInput / textComposition
gui->update(dt);
while (auto e = gui->nextEvent()) {
    if (e->type == EGuiEvent::kClick && e->name == "resume") { /* the game decides */ }
}
gui->draw();                      // IDraw2D::submit per visible root, lowest priority first
draw2d->flush(0, width, height);  // the host flushes
```

Input arrives as plain calls because `IPlatform` hands raw `SDL_Event`s to its hook and the module must not include SDL: the host translates (pointer in target pixels; `kGuiModShortcut` is Ctrl, or Cmd on macOS). `wantsMouse()` / `wantsKeyboard()` tell the game when the GUI uses the input.

The header-only helper `gui::feedInput(gui, platform, events, state)` does that translation from `IPlatform` (mouse position and buttons by edge, wheel, modifiers, 18 keys, text, the first gamepad's d-pad / left stick / south / east buttons as `navigate`). `state` (`gui::InputState_t`) belongs to the caller, so the helper has no state of its own:

```cpp
gui::InputState_t input;              // the host keeps it
// every frame, after platform->pumpEvents():
gui::feedInput(*gui, *platform, platform->events(), input);
```

## Tree and handles

- `WidgetId_t` = index + generation into flat arrays. A destroyed widget's id never resolves again; every call with a stale id does nothing and getters return empty values.
- `create(type, parent)`, `destroy` (the subtree goes with it), `reparent` (refuses cycles), `setOrder` (sibling position = draw order, later is above), `setName` / `find`, `setUserData`, `setVisible` (no space, no drawing, no input), `setEnabled` (state `kDisabled`, no input, no focus), `setHitTestable` (false: the pointer goes through), `setFocusable`, `setNotify` (raw pointer events + clicks for any widget), `markDirty` (redraw a custom widget).
- Roots are screens: own size (target pixels), scale (`scale * gui_scale`, or derived from a design size: `min(size / designSize) * gui_scale`), visibility and input priority (higher roots get the pointer first and are drawn last).

## Styles

Typed properties (`GuiStyle_t`, every field optional). Lengths are `gui::dp(x)`, `gui::percent(x)`, `gui::autoLength()` or a theme size `gui::sizeVar("name")`; colours are `gui::rgba(...)` or `gui::colorVar("name")`.

| Group | Properties |
| --- | --- |
| Size | `width`, `height`, `minWidth`, `minHeight`, `maxWidth`, `maxHeight` |
| Box | `margin`, `padding` (`gui::edges`), `borderWidth` (also takes layout space) |
| Flex | `flexDirection` (default column), `flexWrap`, `flexGrow` (0), `flexShrink` (0), `flexBasis`, `gap`, `justify`, `alignItems` (stretch), `alignSelf`, `alignContent` |
| Position | `position` (relative / absolute), `inset` (left / top / right / bottom), `clip` (children cut to the box) |
| Look | `background`, `borderColor`, `cornerRadius`, `image` (texture, uv, nine-slice borders in texture pixels), `imageTint`, `opacity` (multiplies down the tree) |
| Text (inherited) | `fontFamily` (a `registerFamily` name), `fontSize`, `textColor`, `textAlign`, `textWrap`, `lineHeight` (× font size, default 1.2), `ellipsis` |

Defaults are Yoga's (no web defaults): column, no shrink.

Resolution, per state level `normal < hover < focused < checked < pressed < disabled`: the type's built-in look, then each class in the order added, then the widget's own style. Theme variables become values; unset text fields come from the parent. `setStyle` and `defineClass` merge (an edge set to `kUndefined` keeps the earlier value). `resolvedStyle(widget)` returns the result. No CSS: nothing beyond class + state.

Slider, progress bar, toggle, checkbox and radio draw parts: `background` is their track / box and `textColor` their fill / knob / mark.

## Layout

Yoga in target pixels (dp × the root's scale). Yoga keeps its own dirty flags: `update()` lays out a root only when something in it changed, and only the changed subtrees. `layoutOf(widget)` is the rectangle in target pixels with scroll offsets applied. Text widgets without children are measured through `IText::measure`.

## Widgets

| Type | What it does | Data |
| --- | --- | --- |
| `kPanel` | box | |
| `kLabel` | text | `setText` |
| `kImage` | the style's `image` | |
| `kButton` | `kClick` on release over itself, Enter / Space when focused | `setText` (when it has no children) |
| `kToggle`, `kCheckbox` | flip `checked`, `kValueChanged` | `setChecked`, `setText` (checkbox) |
| `kRadio` | checks itself, unchecks its group (same root + `setGroup`) | |
| `kSlider` | press / drag / arrows / Home / End, stepped | `setRange(min, max, step)`, `setValue` |
| `kProgressBar` | display | `setRange`, `setValue` |
| `kScrollView` | wheel, content drag (a press on a child turns into a drag after 8 dp), scroll-bar thumb drag, clipping | `setScroll` |
| `kList` | virtualized: only visible rows exist; rows are reused | `setListRows(count, rowHeight)`, `setRowBinder` or `kRowBind` events, `refreshList`, `rowIndexOf` |
| `kGrid` | children in N columns (wrap) | `setGridColumns` |
| `kTabs` | header strip selects one page | `addTab(label)` → page panel, `setSelected` |
| `kDropdown` | popup list above everything, mouse and keys | `setItems`, `setSelected` |
| `kModal` | fills its root, drawn above (make it the last child of the root), blocks pointer, keys and tab order outside it | |
| `kTooltip` | child of the widget it explains; shows near the pointer after `gui_tooltip_delay` of hover; never takes the pointer | `setText` |
| `kTextInput` | caret, selection (mouse, shift + arrows, select all), copy / cut / paste, IME composition, max length (code points), password (bullets, never copied), `kTextChanged`, `kSubmit` on Enter | `setText`, `setMaxLength`, `setPassword`, `setPlaceholder`, `setSelection` |
| `kCustom` | the game's callback returns a `Draw2DList_t` (copied in) | `setCustomDraw` |

Clipboard: through `IPlatform::clipboardText / setClipboardText` when a platform was given, else kept inside the module. Focusing a text input calls `IPlatform::startTextInput` (on-screen keyboard on phones).

## Input and events

- Hit testing: topmost visible, hit-testable widget; later siblings are above earlier ones; clipping parents cut their children; roots by priority; an open dropdown popup first; an open modal swallows every point of its root.
- A press goes to the nearest interactive ancestor of the widget under the pointer (or one with `setNotify`); that widget holds the pointer until release (capture). `kHover` is set on the hovered widget and its ancestors; `kPressed` while the press is held over it.
- `setNotify` widgets get `kPointerDown` / `kPointerUp` in capture (root → parent), target, bubble (parent → root) order, plus `kPointerEnter` / `Leave` and `kClick`.
- Focus: a press focuses the nearest focusable ancestor (or clears focus); Tab / Shift+Tab walk focusable, visible, enabled widgets in tree order (only inside an open modal when there is one).
- Events: `kClick`, `kValueChanged` (checked / value / index / scroll offset), `kTextChanged`, `kSubmit`, `kFocusGained`, `kFocusLost`, `kRowBind` (`widget` = list, `target` = row, `index`, `created`), raw pointer events, `kAnimationEnd` (`text` = animation), `kScreenLoaded` / `kScreenFailed` (`index` = request, `text` = error), `kCancel`, drag and drop events (below). Each carries the widget, its name and user data.
- Text input: the caret blinks (`gui_caret_blink` seconds per phase, 0 = steady; typing and moving show it again); Ctrl / Alt (Cmd / Option on macOS) + left / right jump words (a password field jumps to its ends).

## Navigation (gamepad and keyboard)

`navigate(EGuiNav)`: `kUp` / `kDown` / `kLeft` / `kRight` move the focus, `kNext` / `kPrevious` are Tab / Shift+Tab, `kActivate` is Enter on the focused widget, `kCancel` cancels a drag, else closes a dropdown, else sends `kCancel` (to the focused widget, or with no widget).

- Scope: the open modal of the focused widget's root, else that root (with no focus: the highest visible root). Nothing outside the scope is chosen.
- Explicit neighbours first: `setNeighbor(widget, kDown, other)` (an explicit neighbour that cannot take focus blocks the move).
- Else spatial: among focusable widgets whose centre lies that way, the lowest `distance along + 2 × distance sideways` (the same row / column wins).
- Nothing there: inside the nearest ancestor with `setNavWrap(container, true)` the search starts again from the opposite side.
- Sliders and tabs take left / right themselves; an open dropdown takes up / down. Arrow keys a focused widget does not use navigate too.
- Scroll views follow the focus: each scroll-view ancestor scrolls just enough to show the focused widget.

## Drag and drop

`setDragSource(widget, type, payload)` makes a widget draggable (`type` is a string the game chooses, `payload` a `uint64_t`); `setDropTypes(widget, {"item", ...})` lists the types a target takes. A press on a source becomes a drag after 8 dp (the press is cancelled: no click). Events: `kDragStart` (source, `text` = type, `payload`), `kDragEnter` / `kDragLeave` (target, `target` = source), `kDrop` (target, `target` = source, `text`, `payload`) on release over a target, `kDragCancel` (source) on release elsewhere, Escape, `navigate(kCancel)` or `cancelDrag()`. `setDragVisual(widget)` names a widget that is shown during the drag, follows the pointer (absolute, top-left at the pointer) and never takes the pointer. `dragging()` tells whether one runs.

## Transforms and world-space roots

`GuiStyle_t::transform` (`translate` dp, `scale`, `rotate` degrees, `origin` as a fraction of the box) is visual only: drawing and hit testing use it, layout does not (`layoutOf` stays the untransformed box). Children are transformed with their parent.

`setRootTransform(root, mat3x2)` maps a root's space to target pixels (a tilted or scaled screen); hit testing maps screen points through its inverse. A root created with `drawnByHost = true` is skipped by `draw()` and by screen hit testing: the host feeds it the pointer in root space (`pointerMoveInRoot(root, p)`, e.g. a ray hit on a 3D panel turned into panel pixels) and draws it with `drawRoot(root)` into its own target, then flushes draw2d there.

## Transitions and keyframe animations

A transition lists the properties that move when their resolved value changes (state, class, theme, `setStyle`):

```cpp
const std::array fade{GuiTransition_t{.property = EGuiProperty::kBackground, .duration = 0.2f,
                                      .easing = {.ease = EGuiEase::kEaseOut}}};
gui->defineClass("button", {.background = gui::rgba(40, 40, 40), .transitions = fade});
gui->defineClass("button", {.background = gui::rgba(80, 80, 80)}, EGuiState::kHover);
```

Animatable (`EGuiProperty`): opacity, background / border / text colour, image tint, width, height, min / max sizes, border width, corner radius, font size, gap, margin, padding, inset, transform. Lengths move only between the same unit (dp with dp, percent with percent); a missing opacity counts as 1 and a missing transform as none. A transition retargeted half way starts from what is shown. Easing: linear, ease-in / out / in-out (the CSS curves) or a cubic bezier (`gui::ease` is the pure function).

Keyframes: `defineAnimation("pulse", {{.time = 0, .style = {.opacity = 1}}, {.time = 1, .style = {.opacity = 0.4f}}})`, then `playAnimation(widget, "pulse", {.duration, .delay, .loop, .pingPong, .easing})` / `stopAnimation(widget, name = all)` / `animating(widget)`. Each property moves between the keyframes that set it. A non-looping animation sends `kAnimationEnd` once (a stopped one does not). A keyframe animation wins over a transition of the same property.

Cost: only animating widgets are resolved again each frame (and their root redrawn); when nothing animates, nothing is resolved or rebuilt. `stats().animations` counts the running ones.

## Data binding

Models are named tables of named values the game sets (`GuiValue_t` = bool, int64, float, string or `GuiRgba_t`):

```cpp
gui->bind(nameLabel, EGuiBind::kText, "player", "name", "Player: {}");  // std::format string, may be a "#key"
gui->bind(volume, EGuiBind::kValue, "settings", "volume");               // two-way
gui->setValue("player", "name", std::string{"Ada"});
```

`EGuiBind`: text, value, checked, selected, visible, enabled, background, text colour, border colour, opacity, rows. Only bindings whose value changed are written in the next `update()` (`stats().bindingsApplied`); setting the same value again does nothing. Slider, toggle / checkbox / radio, dropdown / tabs and text input write back when the player changes them (keeping the value's type; a formatted text binding is one-way).

Lists from an array model: `setRowCount(model, n)`, `setRowValue(model, row, key, value)`; `bind(list, kRows, model, "")` keeps the list's row count equal to the model's. A binding inside a list row reads the row's data row (the row widget's index), so a reused row shows its new row by itself.

## Localization

`setTranslate(fn, user)`: texts that start with `#` (`setText`, items, tab labels, binding formats, file texts) are keys; the module asks `fn(key without '#', user)` for the text. `##` starts a literal `#`. Text inputs never translate what the player typed. `retranslate()` asks again for every key (after a language change).

## Themes

`setThemeColor` / `setThemeSize` set the current value of a variable. `defineThemeColor(theme, name, value)` / `defineThemeSize` store named sets; `setTheme("dark")` applies one (every widget using a variable is resolved again, transitions included), `theme()` returns the current name.

## Screen files and style sheets

`loadScreen(path, parent)` returns a request id (0: unsafe path, no such parent); the file and the style sheets it names are read and parsed in a job, and applied in a later `update()`, which sends `kScreenLoaded` (`index` = request, `widget` = the built top widget, `created` = first load) or `kScreenFailed` (`text` = `file: /json/path: what`, or nlohmann's `line N, column M` for syntax errors). A failed load builds nothing (class names and the theme are checked before anything is built). Unknown keys are errors. `loadStyleSheet(path)` loads a sheet alone. `screenWidget(request)`, `unloadScreen(request)` (destroys the tree, stops watching).

**Hot reload** (`gui_hot_reload`, default off): changed files (the screen and its sheets) are read again; the classes of the sheets are defined anew, the old tree is destroyed and the new one built at the same sibling position. **Names stay, ids of rebuilt widgets change**: find widgets again by name after `kScreenLoaded` with `created == false`. A file that fails keeps what is on screen. Bindings and translations come back by themselves (they are in the file); game-set state (texts set from code, handlers keyed by id) has to be set again.

Screen file (`assets/gui/test_screen.json` is a working one):

```jsonc
{
    "styles": ["gui/main.style.json"],          // style sheets, applied first, in order
    "root": {
        "type": "panel",                        // panel label image button toggle checkbox radio slider progress
                                                // scroll list grid tabs dropdown modal tooltip input custom
        "name": "menu",
        "classes": ["menu"],                    // or "menu wide"
        "style": {"padding": 12, ":hover": {"background": "#202020"}},
        "children": [
            {"type": "label", "text": "#menu.title"},
            {"type": "label", "bind": {"text": {"model": "player", "key": "name", "format": "Player: {}"}}},
            {"type": "button", "name": "play", "text": "Play", "neighbors": {"down": "volume"}},
            {"type": "slider", "name": "volume", "range": [0, 1, 0.1], "value": 0.5, "bind": {"value": "settings.volume"}},
            {"type": "toggle", "checked": true}, {"type": "radio", "group": 1},
            {"type": "dropdown", "items": ["#q.low", "#q.high"], "selected": 1},
            {"type": "input", "placeholder": "Name", "maxLength": 16, "password": false},
            {"type": "grid", "columns": 4, "wrap": true},
            {"type": "tabs", "children": [{"type": "panel", "tab": "General"}, {"type": "panel", "tab": "Audio"}]},
            {"type": "list", "style": {"height": 200}, "rowHeight": 24, "bind": {"rows": "scores"},
             "row": {"children": [{"type": "label", "bind": {"text": "scores.name"}}]}},
            {"type": "panel", "drag": {"type": "item", "payload": 7}},
            {"type": "panel", "accept": ["item"]}
        ]
    }
}
```

Other node keys: `visible`, `enabled`, `focusable`, `hitTestable`, `notify` (booleans), `userData` (number), `wrap` (`setNavWrap`). A screen file may also hold every style sheet key.

Style sheet:

```jsonc
{
    "colors": {"accent": "#3080ff", "panel": [20, 20, 30, 255]},   // current values (setThemeColor)
    "sizes": {"pad": 8},
    "themes": {"light": {"colors": {"panel": "#f0f0f0"}, "sizes": {"pad": 10}}},
    "theme": "light",                                               // switch to it after loading
    "classes": {
        "menu": {"width": 300, "padding": "$pad", "gap": 4, "background": "$panel"},
        "menuButton": {
            "height": 40, "background": "$accent",
            "transitions": [{"property": "background", "duration": 0.2, "delay": 0, "easing": "ease-out"}],
            ":hover": {"background": "#ffffff", "transform": {"scale": 1.05}}
        }
    },
    "animations": {"pulse": [{"time": 0, "opacity": 1}, {"time": 0.5, "opacity": 0.5}, {"time": 1, "opacity": 1}]}
}
```

Values: a length is a number (dp), `"auto"`, `"50%"` or `"$size"`; a colour `"#rrggbb"`, `"#rrggbbaa"`, `[r, g, b(, a)]` (0–255) or `"$color"`; edges one length, `[vertical, horizontal]`, `[left, top, right, bottom]` or `{"left": ..}`; a transform `{"translate": [x, y], "scale": s or [x, y], "rotate": degrees, "origin": [x, y]}`; easing `"linear"`, `"ease-in"`, `"ease-out"`, `"ease-in-out"` or `[x1, y1, x2, y2]`. Style keys are the `GuiStyle_t` field names; enum values are written as in CSS (`"row"`, `"space-between"`, `"absolute"` ...). States: `:hover`, `:focused`, `:checked`, `:pressed`, `:disabled`. Comments are allowed.

## Inspector

`describe(widget)` returns type, name, classes, state, rectangle, text and the resolved style (in the style-sheet names) as text; `widgetAt(position)` is the topmost visible widget under a point, hit-testable or not. `debugui` can show both.

## Drawing

`draw()` rebuilds the list of a root only when something in it changed (style, layout, scroll, text, state), else submits the stored one. Quads in tree order; neighbouring quads with the same texture, mode, scissor and mask merge into one command. Clipping widgets (`clip`, scroll views, lists, inputs) set a scissor; with a corner radius also the rounded mask. Rounded backgrounds use the mask of their own quad. Glyph atlas pages of `IText` become `kR8` draw2d textures (`kAlpha` for bitmap pages, `kSdf` for SDF pages); only dirty rows are uploaded, and only in frames that laid out text.

`stats()`: widgets, roots laid out, styles resolved, lists built / submitted, draw commands, vertices, glyphs, atlas uploads, running animations, bindings applied.

Variables (on the `IVars` given to `initialize`): `gui_scale` (dp → pixel multiplier), `gui_tooltip_delay` (seconds), `gui_debug_bounds` (outline every widget), `gui_caret_blink` (seconds per phase, 0 = no blink), `gui_hot_reload` (watch loaded screen files, default off).

## Limits

- The rebuild unit is a root: one changed widget rebuilds its root's list (stored per root, not per widget). A blinking caret or a running animation rebuilds its root's list each phase / frame.
- A rounded background replaces an outer rounded mask for that quad (draw2d has one mask per command); a border with a corner radius but no background is drawn with square corners.
- Under a rotated transform, clipping (scissor and rounded mask) uses the axis-aligned bounds of the transformed box: rotated clips are approximate. Tooltips, the dropdown popup and the drag visual follow the root transform but ignore widget transforms.
- Lists have one fixed row height.
- Text input is one line (no multi-line input). Caret moves by clusters (from `IText`). No undo.
- Only the left pointer button drives widgets; touch is not routed yet (the host may send a finger as the pointer). `feedInput` reads presses, not key repeats, and no IME composition (the host sends `textComposition` itself); gamepad: the first one only.
- A focused slider takes all four arrow keys itself (value steps), so arrow keys never move focus away from it; `navigate(kUp / kDown)` (gamepad, `feedInput`) does.
- Bindings: one model value per bound property, formats through `std::format` (a bad format shows the plain value); text bindings with a format are one-way.
- Hot reload rebuilds the whole screen: widget ids change and state set from code is lost (see above).
- Every call is main-thread only; nothing throws.
