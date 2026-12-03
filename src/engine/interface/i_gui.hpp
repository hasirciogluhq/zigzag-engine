#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <glm/mat3x2.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

#include "engine/interface/i_draw2d.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_text.hpp"

namespace zigzag {

class IVars;

// gui.dll: the engine's own retained-mode GUI for players (menus, HUD, inventories). The game builds a tree of
// widgets once and changes it; the module lays it out (flexbox), routes input and hands draw lists to IDraw2D.
// Nothing is rebuilt per frame: a frame that changes nothing does no layout and re-submits the same list.
//
// Units: style lengths are dp (design pixels). A root turns them into target pixels with its scale (root scale *
// the `gui_scale` variable, or derived from a design size). Positions given to and returned by the module
// (pointer, layoutOf) are target pixels, origin top-left.
//
// Every call is main-thread only. Nothing throws. A stale or invalid WidgetId_t is refused (the call does nothing
// and getters return their empty value).

// Index + generation; generation 0 is invalid. A destroyed widget's id never resolves again.
struct WidgetId_t {
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool valid() const { return generation != 0; }
    [[nodiscard]] constexpr explicit operator bool() const { return valid(); }
    friend constexpr bool operator==(const WidgetId_t&, const WidgetId_t&) = default;
};

enum class EWidget : uint8_t {
    kRoot,         // made by createRoot only
    kPanel,        // a box: background, border, children
    kLabel,        // text
    kImage,        // a texture (style image), with nine-slice borders
    kButton,       // click; may hold a label (setText) and children
    kToggle,       // on / off switch (checked)
    kCheckbox,     // box + optional text (checked)
    kRadio,        // one of a group (setGroup) is checked
    kSlider,       // value in [min, max], step
    kProgressBar,  // value in [min, max], display only
    kScrollView,   // children larger than the view scroll (wheel, drag, scroll bars)
    kList,         // virtualized: setListRows; only visible rows exist, filled by kRowBind / the bind callback
    kGrid,         // children in setGridColumns columns
    kTabs,         // addTab pages; a header strip selects one
    kDropdown,     // setItems; opens a popup list, value = selected index
    kModal,        // fills its root, drawn above, blocks pointer and keys to everything outside it
    kTooltip,      // child of the widget it explains; shown after `gui_tooltip_delay` of hover
    kTextInput,    // one line of editable text: caret, selection, clipboard, IME composition, max length, password
    kCustom,       // the game draws it (setCustomDraw)
};

// ---------------------------------------------------------------------------
// Style values
// ---------------------------------------------------------------------------
enum class EGuiUnit : uint8_t { kUndefined, kAuto, kDp, kPercent };

// `var` names a theme size (setThemeSize); when set it replaces value / unit (unit kDp). Read during the call only.
struct GuiLength_t {
    float value = 0.0f;
    EGuiUnit unit = EGuiUnit::kUndefined;
    std::string_view var;
};

// `var` names a theme colour (setThemeColor); when set it replaces rgba. Read during the call only.
struct GuiColor_t {
    uint32_t rgba = 0;  // packColor() layout
    std::string_view var;
};

// kUndefined edges are left as they are.
struct GuiEdges_t {
    GuiLength_t left;
    GuiLength_t top;
    GuiLength_t right;
    GuiLength_t bottom;
};

// A texture drawn over the widget's box. slice > 0: nine-slice, the borders keep their size (texture pixels * scale)
// and the middle stretches.
struct GuiImage_t {
    Draw2DTexture_t texture = kNoDraw2DTexture;
    glm::vec2 size{0.0f};  // texture pixels (needed for nine-slice)
    Draw2DRect_t uv{0.0f, 0.0f, 1.0f, 1.0f};
    float sliceLeft = 0.0f;  // texture pixels
    float sliceTop = 0.0f;
    float sliceRight = 0.0f;
    float sliceBottom = 0.0f;
};

enum class EGuiFlexDirection : uint8_t { kColumn, kRow, kColumnReverse, kRowReverse };
enum class EGuiWrap : uint8_t { kNoWrap, kWrap, kWrapReverse };
enum class EGuiJustify : uint8_t { kStart, kCenter, kEnd, kSpaceBetween, kSpaceAround, kSpaceEvenly };
enum class EGuiAlign : uint8_t { kAuto, kStart, kCenter, kEnd, kStretch, kBaseline, kSpaceBetween, kSpaceAround };
enum class EGuiPosition : uint8_t { kRelative, kAbsolute };
enum class EGuiTextAlign : uint8_t { kStart, kCenter, kEnd };

// A visual-only transform: applied when drawing and to hit testing, never to layout (layoutOf stays the untransformed
// box). Children are transformed with their parent.
struct GuiTransform_t {
    glm::vec2 translate{0.0f};  // dp
    glm::vec2 scale{1.0f};
    float rotate = 0.0f;         // degrees, clockwise on screen (y points down)
    glm::vec2 origin{0.5f};      // pivot as a fraction of the box (0.5, 0.5 = its centre)
};

// What a transition or a keyframe animation can animate. Lengths animate only between two values of the same unit
// (dp with dp, percent with percent); a missing opacity counts as 1 and a missing transform as none.
enum class EGuiProperty : uint8_t {
    kOpacity, kBackground, kBorderColor, kTextColor, kImageTint,
    kWidth, kHeight, kMinWidth, kMinHeight, kMaxWidth, kMaxHeight,
    kBorderWidth, kCornerRadius, kFontSize, kGap,
    kMargin, kPadding, kInset,  // per edge
    kTransform,
};
inline constexpr std::size_t kGuiPropertyCount = 19;

enum class EGuiEase : uint8_t { kLinear, kEaseIn, kEaseOut, kEaseInOut, kCubicBezier };

struct GuiEasing_t {
    EGuiEase ease = EGuiEase::kLinear;
    glm::vec4 bezier{0.0f, 0.0f, 1.0f, 1.0f};  // kCubicBezier: x1, y1, x2, y2 (x clamped to 0..1), like CSS
};

// When the resolved value of `property` changes (state, class, theme, setStyle), it moves from the value shown to the
// new one over `duration` seconds after `delay`.
struct GuiTransition_t {
    EGuiProperty property = EGuiProperty::kOpacity;
    float duration = 0.2f;
    float delay = 0.0f;
    GuiEasing_t easing;
};

// Every field is optional: only the fields that are set take part. Text fields (font .. ellipsis) inherit from the
// parent when no class or widget style sets them.
struct GuiStyle_t {
    // layout (Yoga flexbox; defaults are Yoga's: column, no wrap, shrink 0 ...)
    std::optional<GuiLength_t> width, height, minWidth, minHeight, maxWidth, maxHeight;
    std::optional<GuiEdges_t> margin, padding;
    std::optional<EGuiFlexDirection> flexDirection;
    std::optional<EGuiWrap> flexWrap;
    std::optional<float> flexGrow, flexShrink;
    std::optional<GuiLength_t> flexBasis;
    std::optional<GuiLength_t> gap;  // between rows and columns
    std::optional<EGuiJustify> justify;
    std::optional<EGuiAlign> alignItems, alignSelf, alignContent;
    std::optional<EGuiPosition> position;
    std::optional<GuiEdges_t> inset;  // left / top / right / bottom offsets (absolute or relative)
    std::optional<bool> clip;         // children are cut to this box (scissor + rounded mask)

    // look
    std::optional<GuiColor_t> background;
    std::optional<GuiLength_t> borderWidth;  // also takes part in layout like padding
    std::optional<GuiColor_t> borderColor;
    std::optional<GuiLength_t> cornerRadius;
    std::optional<GuiImage_t> image;
    std::optional<GuiColor_t> imageTint;
    std::optional<float> opacity;  // 0..1, multiplies down the tree

    // text (inherited)
    std::optional<std::string_view> fontFamily;  // a name given to registerFamily ("" = the default); read during the call
    std::optional<GuiLength_t> fontSize;
    std::optional<GuiColor_t> textColor;
    std::optional<EGuiTextAlign> textAlign;
    std::optional<bool> textWrap;
    std::optional<float> lineHeight;  // multiple of the font size (default 1.2)
    std::optional<bool> ellipsis;     // cut overflowing text with "…"

    // motion (not inherited)
    std::optional<GuiTransform_t> transform;
    // Copied by the call (empty: not set; a later layer that sets it replaces the whole list). resolvedStyle() returns
    // a span into the module's own copy, valid until shutdown().
    std::span<const GuiTransition_t> transitions;
};

// One step of a keyframe animation: the animatable fields of `style` (EGuiProperty) at `time` (0..1 of the run).
// A property may appear in some keyframes only: it moves between the keyframes that set it.
struct GuiKeyframe_t {
    float time = 0.0f;
    GuiStyle_t style;
};

struct GuiPlay_t {
    float duration = 1.0f;  // seconds for 0 -> 1 (ping-pong: 0 -> 1 -> 0 takes twice as long)
    float delay = 0.0f;
    bool loop = false;      // forever (no kAnimationEnd)
    bool pingPong = false;  // forward, then backward
    GuiEasing_t easing;     // over each 0 -> 1 run
};

// Later states win: normal < hover < focused < checked < pressed < disabled.
enum class EGuiState : uint8_t { kNormal, kHover, kFocused, kChecked, kPressed, kDisabled };
inline constexpr std::size_t kGuiStateCount = 6;

// ---------------------------------------------------------------------------
// Input in (the host translates its platform events into these calls)
// ---------------------------------------------------------------------------
enum class EGuiPointerButton : uint8_t { kLeft, kRight, kMiddle };

enum class EGuiKey : uint8_t {
    kTab, kEnter, kEscape, kSpace, kBackspace, kDelete,
    kLeft, kRight, kUp, kDown, kHome, kEnd, kPageUp, kPageDown,
    kA, kC, kV, kX,  // with kGuiModShortcut: select all, copy, paste, cut
};

using GuiModifiers_t = uint8_t;
inline constexpr GuiModifiers_t kGuiModShift = 1;
inline constexpr GuiModifiers_t kGuiModShortcut = 2;  // Ctrl, or Cmd on macOS (the host decides)
inline constexpr GuiModifiers_t kGuiModAlt = 4;
// Text input: Left / Right / Backspace / Delete with kGuiModShortcut or kGuiModAlt jump or delete whole words.

// Gamepad / keyboard navigation (navigate()). Directions move focus to the nearest focusable widget that way (inside
// an open modal when there is one); kActivate presses the focused widget (Enter); kCancel cancels a drag, closes an
// open dropdown, or else sends kCancel for the game to decide (back, close).
enum class EGuiNav : uint8_t { kUp, kDown, kLeft, kRight, kNext, kPrevious, kActivate, kCancel };

// ---------------------------------------------------------------------------
// Events out (the game polls nextEvent; the engine never decides what a button does)
// ---------------------------------------------------------------------------
enum class EGuiEvent : uint8_t {
    kClick,         // button (and any widget with setNotify) was pressed and released over itself
    kValueChanged,  // toggle / checkbox / radio (checked), slider (value), dropdown / tabs (index), scroll view (value = offset y)
    kTextChanged,   // text input: text
    kSubmit,        // text input: Enter
    kFocusGained,
    kFocusLost,
    kRowBind,       // list (widget) : row widget `target` must now show data row `index` (created: new row, build its children)
    kPointerDown,   // only for widgets with setNotify(true); phase tells capture / target / bubble
    kPointerUp,
    kPointerEnter,
    kPointerLeave,
    kAnimationEnd,  // a keyframe animation that does not loop ended (text = its name)
    kScreenLoaded,  // loadScreen / loadStyleSheet: index = request id, widget = the top widget built (none for a
                    // style sheet), created = true the first time, false after a hot reload
    kScreenFailed,  // index = request id, text = the error (file and place); nothing was built or changed
    kCancel,        // navigate(kCancel) / Escape with nothing to cancel (widget = the focused one, may be none)
    kDragStart,     // widget = the drag source; text = drag type, payload
    kDragEnter,     // widget = a drop target that accepts the drag; target = the source
    kDragLeave,
    kDrop,          // widget = the drop target, target = the source, text = drag type, payload
    kDragCancel,    // widget = the source: released over nothing that accepts, Escape, navigate(kCancel), cancelDrag()
};

enum class EGuiPhase : uint8_t { kTarget, kCapture, kBubble };

struct GuiEvent_t {
    EGuiEvent type = EGuiEvent::kClick;
    WidgetId_t widget;
    std::string name;  // the widget's name
    uint64_t userData = 0;
    EGuiPhase phase = EGuiPhase::kTarget;
    WidgetId_t target;  // pointer events: the widget under the pointer (== widget in the target phase)
    float value = 0.0f;
    int64_t index = -1;  // dropdown / tabs selection, list data row
    bool checked = false;
    bool created = false;  // kRowBind: the row widget is new; kScreenLoaded: first load (not a reload)
    std::string text;      // kTextChanged / kSubmit, animation name, drag type, load error
    uint64_t payload = 0;  // drag and drop
    glm::vec2 pointer{0.0f};
};

// ---------------------------------------------------------------------------
// Data binding: named models of named values the game sets; widgets show them. The engine never knows what they mean.
// ---------------------------------------------------------------------------
struct GuiRgba_t {
    uint32_t rgba = 0;  // packColor() layout
    friend constexpr bool operator==(const GuiRgba_t&, const GuiRgba_t&) = default;
};

// Note: a double does not convert (write 0.5f); an int becomes int64_t, a string literal std::string.
using GuiValue_t = std::variant<bool, int64_t, float, std::string, GuiRgba_t>;

enum class EGuiBind : uint8_t {
    kText,         // label / button / checkbox text (formatted); two-way for a text input without a format
    kValue,        // slider / progress value; two-way for a slider
    kChecked,      // toggle / checkbox / radio; two-way
    kSelected,     // dropdown / tabs index; two-way
    kVisible,
    kEnabled,
    kBackground,   // own style colours (a GuiRgba_t or an int64 rgba)
    kTextColor,
    kBorderColor,
    kOpacity,
    kRows,         // a list: its row count is the array model's (setRowCount); the key is not used
};

// Localization: text "#key" is shown as translate("key"). "##" at the start shows a literal '#'.
using GuiTranslateFn = std::string (*)(std::string_view key, void* user);

// A list row filler, called during update() for every row that needs (new) data; instead of kRowBind events.
using GuiRowBindFn = void (*)(WidgetId_t list, WidgetId_t row, int64_t index, bool created, void* user);

// A custom widget's drawing: return a list in target pixels; it is valid until the callback returns (the module
// copies it). Commands without a scissor get the widget's clip. Called whenever the root's list is rebuilt.
using GuiCustomDrawFn = Draw2DList_t (*)(WidgetId_t widget, const Draw2DRect_t& rect, float opacity, void* user);

struct GuiDesc_t {
    IDraw2D* draw2d = nullptr;  // textures for glyph atlas pages, submit() of the lists
    IText* text = nullptr;      // every word drawn
    // `gui_scale`, `gui_tooltip_delay`, `gui_debug_bounds`, `gui_caret_blink`, `gui_hot_reload`
    IVars* vars = nullptr;
    // Optional: the system clipboard and the on-screen keyboard. Without it the clipboard stays inside the module.
    IPlatform* platform = nullptr;
    FamilyId_t defaultFamily = kNoFamily;  // IText family used when no style names one (required)
};

struct GuiRootDesc_t {
    std::string_view name;
    glm::vec2 size{0.0f};        // target pixels
    float scale = 1.0f;          // dp -> pixels (multiplied by gui_scale)
    glm::vec2 designSize{0.0f};  // > 0: scale = min(size / designSize) * gui_scale instead
    int priority = 0;            // higher roots get the pointer first
    bool visible = true;
    // true: draw() skips it; the host calls drawRoot() and flushes draw2d into its own texture (a 3D panel).
    bool drawnByHost = false;
};

struct GuiStats_t {
    uint32_t widgets = 0;
    uint32_t dirtyLayouts = 0;    // roots laid out by the last update()
    uint32_t stylesResolved = 0;  // widgets whose style was resolved by the last update()
    uint32_t listsBuilt = 0;      // draw lists rebuilt by the last draw()
    uint32_t listsSubmitted = 0;
    uint32_t drawCommands = 0;    // in the lists of the last draw()
    uint32_t vertices = 0;
    uint32_t glyphs = 0;          // glyph quads in the lists of the last draw()
    uint32_t atlasUploads = 0;    // dirty rectangles uploaded by the last draw()
    uint32_t animations = 0;      // transitions and keyframe animations running after the last update()
    uint32_t bindingsApplied = 0; // bound widget properties written by the last update()
};

class IGui {
public:
    virtual ~IGui() = default;

    [[nodiscard]] virtual bool initialize(const GuiDesc_t& desc) = 0;
    // Destroys every widget and texture it made.
    virtual void shutdown() = 0;
    [[nodiscard]] virtual const std::string& lastError() const = 0;

    // --- roots ("screens": HUD, pause menu ...) ---
    [[nodiscard]] virtual WidgetId_t createRoot(const GuiRootDesc_t& desc) = 0;
    virtual void setRootSize(WidgetId_t root, glm::vec2 size) = 0;
    virtual void setRootScale(WidgetId_t root, float scale, glm::vec2 designSize = glm::vec2{0.0f}) = 0;
    virtual void setRootVisible(WidgetId_t root, bool visible) = 0;
    virtual void setRootPriority(WidgetId_t root, int priority) = 0;
    [[nodiscard]] virtual float rootScale(WidgetId_t root) const = 0;  // the dp -> pixel factor in use
    // World-space root: its list is drawn through this 2D affine transform (root space -> target pixels), and
    // pointerMove positions are mapped back through it. Identity = a plain screen.
    virtual void setRootTransform(WidgetId_t root, const glm::mat3x2& transform) = 0;

    // --- tree ---
    // parent: a root or any widget. Invalid parent or type kRoot: an invalid id.
    [[nodiscard]] virtual WidgetId_t create(EWidget type, WidgetId_t parent) = 0;
    // Destroys the widget and its whole subtree (a root too). Their ids become stale.
    virtual void destroy(WidgetId_t widget) = 0;
    // Moves the widget (with its subtree) under another parent, at the end. false: invalid ids or a cycle.
    virtual bool reparent(WidgetId_t widget, WidgetId_t parent) = 0;
    // Position among its siblings (0 = first = drawn first, below the others). Clamped.
    virtual void setOrder(WidgetId_t widget, uint32_t order) = 0;
    [[nodiscard]] virtual bool alive(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual EWidget typeOf(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual WidgetId_t parentOf(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual WidgetId_t rootOf(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual uint32_t childCount(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual WidgetId_t child(WidgetId_t widget, uint32_t index) const = 0;
    virtual void setName(WidgetId_t widget, std::string_view name) = 0;
    [[nodiscard]] virtual std::string_view nameOf(WidgetId_t widget) const = 0;
    // First widget with that name (tree order; roots by creation). within: search only that subtree.
    [[nodiscard]] virtual WidgetId_t find(std::string_view name, WidgetId_t within = WidgetId_t{}) const = 0;
    virtual void setUserData(WidgetId_t widget, uint64_t userData) = 0;
    [[nodiscard]] virtual uint64_t userData(WidgetId_t widget) const = 0;
    virtual void setVisible(WidgetId_t widget, bool visible) = 0;  // false: no layout space, no drawing, no input
    [[nodiscard]] virtual bool visible(WidgetId_t widget) const = 0;
    virtual void setEnabled(WidgetId_t widget, bool enabled) = 0;  // false: kDisabled state, no input, no focus
    [[nodiscard]] virtual bool enabled(WidgetId_t widget) const = 0;
    // false: the pointer goes through it (to what is below / its parent).
    virtual void setHitTestable(WidgetId_t widget, bool hitTestable) = 0;
    // Overrides the type's default (buttons, inputs ... are focusable).
    virtual void setFocusable(WidgetId_t widget, bool focusable) = 0;
    // true: the widget gets kPointerDown / Up / Enter / Leave events (capture and bubble phases included) and kClick.
    virtual void setNotify(WidgetId_t widget, bool notify) = 0;
    // The game asks for a redraw (a custom widget whose content changed).
    virtual void markDirty(WidgetId_t widget) = 0;

    // --- styles ---
    // Gives an IText family a name that styles use in fontFamily. Registering a name again replaces its family.
    virtual void registerFamily(std::string_view name, FamilyId_t family) = 0;
    // Merges the set fields into the widget's own style for that state.
    virtual void setStyle(WidgetId_t widget, const GuiStyle_t& style, EGuiState state = EGuiState::kNormal) = 0;
    virtual void clearStyle(WidgetId_t widget) = 0;
    // Defines or extends a class (merges). Widgets using it update.
    virtual void defineClass(std::string_view name, const GuiStyle_t& style, EGuiState state = EGuiState::kNormal) = 0;
    // Classes apply in the order added, before the widget's own style. Max 8 per widget. false: unknown class / full.
    virtual bool addClass(WidgetId_t widget, std::string_view name) = 0;
    virtual void removeClass(WidgetId_t widget, std::string_view name) = 0;
    [[nodiscard]] virtual bool hasClass(WidgetId_t widget, std::string_view name) const = 0;
    virtual void setThemeColor(std::string_view name, uint32_t rgba) = 0;
    virtual void setThemeSize(std::string_view name, float dp) = 0;
    // The style values that apply now (after classes, states, theme, inheritance and running animations), lengths in dp.
    [[nodiscard]] virtual GuiStyle_t resolvedStyle(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual bool inState(WidgetId_t widget, EGuiState state) const = 0;

    // --- themes: named sets of theme colours and sizes; setTheme copies one into the values in use ---
    virtual void defineThemeColor(std::string_view theme, std::string_view name, uint32_t rgba) = 0;
    virtual void defineThemeSize(std::string_view theme, std::string_view name, float dp) = 0;
    // Everything restyles (transitions run). false: no such theme.
    virtual bool setTheme(std::string_view theme) = 0;
    [[nodiscard]] virtual std::string_view theme() const = 0;

    // --- animation (advanced in update(); only animating widgets cost anything) ---
    // Defines or replaces a named keyframe animation (keys sorted by time by the module).
    virtual void defineAnimation(std::string_view name, std::span<const GuiKeyframe_t> keys) = 0;
    // Starts (or restarts) it on the widget. false: unknown name or widget.
    virtual bool playAnimation(WidgetId_t widget, std::string_view name, const GuiPlay_t& play = {}) = 0;
    // Stops it (empty name: every animation and transition of the widget); no kAnimationEnd.
    virtual void stopAnimation(WidgetId_t widget, std::string_view name = {}) = 0;
    [[nodiscard]] virtual bool animating(WidgetId_t widget) const = 0;

    // --- data binding ---
    // Creates the model / key on first use. Only bound widgets whose value changed are touched in update().
    virtual void setValue(std::string_view model, std::string_view key, const GuiValue_t& value) = 0;
    [[nodiscard]] virtual std::optional<GuiValue_t> modelValue(std::string_view model, std::string_view key) const = 0;
    // An array model: rows of values. Bindings inside a list row read the values of that row's data index.
    virtual void setRowCount(std::string_view model, int64_t count) = 0;
    virtual void setRowValue(std::string_view model, int64_t row, std::string_view key, const GuiValue_t& value) = 0;
    [[nodiscard]] virtual std::optional<GuiValue_t> rowValue(std::string_view model, int64_t row, std::string_view key) const = 0;
    // One binding per (widget, what); binding again replaces it. format: std::format text with one argument
    // ("HP {}", "{:.1f} s"); a format starting with '#' is translated first. false: stale widget or empty model.
    virtual bool bind(WidgetId_t widget, EGuiBind what, std::string_view model, std::string_view key,
                      std::string_view format = {}) = 0;
    virtual void unbind(WidgetId_t widget, EGuiBind what) = 0;

    // --- localization ---
    // Text set as "#key" (setText, setItems, addTab, files) is asked from fn. The engine holds no language tables.
    virtual void setTranslate(GuiTranslateFn fn, void* user) = 0;
    // Asks fn again for every "#key" text (the language changed).
    virtual void retranslate() = 0;

    // --- layout files and style sheets (docs/gui.md) ---
    // Reads a screen file ("gui/menu.json") and the style sheets it names in a job; the tree is built under parent in
    // a later update() (kScreenLoaded / kScreenFailed with this id). 0: refused (bad path, invalid parent).
    [[nodiscard]] virtual uint32_t loadScreen(std::string_view path, WidgetId_t parent) = 0;
    // A style sheet alone ("gui/theme.style.json"): classes, animations, themes.
    [[nodiscard]] virtual uint32_t loadStyleSheet(std::string_view path) = 0;
    // The top widget a screen request built (a hot reload builds a new one: ids change, names stay).
    [[nodiscard]] virtual WidgetId_t screenWidget(uint32_t request) const = 0;
    // Destroys what the request built and stops watching its files.
    virtual void unloadScreen(uint32_t request) = 0;

    // --- layout ---
    // Computed rectangle in target pixels (scroll offsets applied) as of the last update().
    [[nodiscard]] virtual Draw2DRect_t layoutOf(WidgetId_t widget) const = 0;

    // --- widget data ---
    virtual void setText(WidgetId_t widget, std::string_view utf8) = 0;  // label, button, checkbox, radio, input, tooltip
    [[nodiscard]] virtual std::string_view text(WidgetId_t widget) const = 0;
    virtual void setChecked(WidgetId_t widget, bool checked) = 0;  // toggle, checkbox, radio (unchecks its group)
    [[nodiscard]] virtual bool checked(WidgetId_t widget) const = 0;
    virtual void setGroup(WidgetId_t radio, uint32_t group) = 0;  // radios with the same group (per root) exclude each other
    virtual void setRange(WidgetId_t widget, float minimum, float maximum, float step = 0.0f) = 0;  // slider, progress
    virtual void setValue(WidgetId_t widget, float value) = 0;  // clamped and stepped; slider / progress
    [[nodiscard]] virtual float value(WidgetId_t widget) const = 0;
    virtual void setItems(WidgetId_t dropdown, std::span<const std::string_view> items) = 0;
    virtual void setSelected(WidgetId_t widget, int64_t index) = 0;  // dropdown item, tabs page
    [[nodiscard]] virtual int64_t selected(WidgetId_t widget) const = 0;
    [[nodiscard]] virtual bool dropdownOpen(WidgetId_t dropdown) const = 0;
    // Tabs: adds a page (a kPanel child) with a header label; returns the page.
    [[nodiscard]] virtual WidgetId_t addTab(WidgetId_t tabs, std::string_view label) = 0;
    virtual void setGridColumns(WidgetId_t grid, uint32_t columns) = 0;
    // Scroll view and list: content offset in pixels (clamped).
    virtual void setScroll(WidgetId_t widget, glm::vec2 offset) = 0;
    [[nodiscard]] virtual glm::vec2 scroll(WidgetId_t widget) const = 0;
    // List: count data rows of rowHeight dp each. Rows are kPanel children made and reused by the module.
    virtual void setListRows(WidgetId_t list, int64_t count, float rowHeight) = 0;
    virtual void setRowBinder(WidgetId_t list, GuiRowBindFn bind, void* user) = 0;
    // Rebinds every visible row (the data changed).
    virtual void refreshList(WidgetId_t list) = 0;
    [[nodiscard]] virtual int64_t rowIndexOf(WidgetId_t row) const = 0;  // -1: not a list row
    virtual void setMaxLength(WidgetId_t input, uint32_t codepoints) = 0;  // 0 = no limit
    virtual void setPassword(WidgetId_t input, bool password) = 0;
    virtual void setPlaceholder(WidgetId_t input, std::string_view utf8) = 0;
    // Caret and selection as byte offsets into text(); anchor == caret: no selection.
    virtual void setSelection(WidgetId_t input, uint32_t anchor, uint32_t caret) = 0;
    [[nodiscard]] virtual glm::uvec2 selection(WidgetId_t input) const = 0;  // x = anchor, y = caret
    virtual void setCustomDraw(WidgetId_t widget, GuiCustomDrawFn draw, void* user) = 0;

    // --- input in ---
    virtual void pointerMove(glm::vec2 position) = 0;  // target pixels
    virtual void pointerButton(EGuiPointerButton button, bool down) = 0;
    virtual void wheel(glm::vec2 delta) = 0;  // notches; y > 0: away from the user (scrolls up)
    virtual void key(EGuiKey key, bool down, GuiModifiers_t modifiers = 0) = 0;
    virtual void textInput(std::string_view utf8) = 0;  // committed text
    // IME text being composed (shown at the caret, not yet in text()). Empty: composition ended.
    virtual void textComposition(std::string_view utf8, uint32_t cursor) = 0;
    // The pointer of a world-space root, already in that root's space (the host projected it onto the panel).
    // Until the next pointerMove only this root sees the pointer.
    virtual void pointerMoveInRoot(WidgetId_t root, glm::vec2 position) = 0;
    // Gamepad / keyboard navigation (see EGuiNav). Arrow keys not used by the focused widget navigate too.
    virtual void navigate(EGuiNav nav) = 0;
    // Explicit neighbour for a direction (kUp .. kRight), used before the spatial search. Invalid other: removes it.
    virtual void setNeighbor(WidgetId_t widget, EGuiNav direction, WidgetId_t other) = 0;
    // Directional moves that find nothing inside this container wrap to its other side.
    virtual void setNavWrap(WidgetId_t container, bool wrap) = 0;
    // The pointer is over a hit-testable widget, or a widget holds the pointer: the game should not use the mouse.
    [[nodiscard]] virtual bool wantsMouse() const = 0;
    // A widget has keyboard focus.
    [[nodiscard]] virtual bool wantsKeyboard() const = 0;
    virtual void setFocus(WidgetId_t widget) = 0;  // invalid id: no focus
    [[nodiscard]] virtual WidgetId_t focused() const = 0;
    [[nodiscard]] virtual WidgetId_t hovered() const = 0;
    // The topmost hit-testable widget at a point (target pixels), as the pointer would find it.
    [[nodiscard]] virtual WidgetId_t hitTest(glm::vec2 position) const = 0;

    // --- drag and drop (left button; a drag starts after the pointer moved 8 dp with the button held) ---
    // The widget can be dragged; type and payload are the game's. Empty type: not a drag source.
    virtual void setDragSource(WidgetId_t widget, std::string_view type, uint64_t payload) = 0;
    // The drag types the widget accepts (empty: none).
    virtual void setDropTypes(WidgetId_t widget, std::span<const std::string_view> types) = 0;
    // A widget the module shows during a drag with its top-left at the pointer (absolute position, not hit-testable)
    // and hides after. Invalid id: no visual.
    virtual void setDragVisual(WidgetId_t visual) = 0;
    [[nodiscard]] virtual bool dragging() const = 0;
    virtual void cancelDrag() = 0;

    // --- inspector (for the debug UI) ---
    // Type, name, classes, states, rectangle and the resolved style, as lines of text.
    [[nodiscard]] virtual std::string describe(WidgetId_t widget) const = 0;
    // The deepest visible widget at a point (target pixels), hit-testable or not.
    [[nodiscard]] virtual WidgetId_t widgetAt(glm::vec2 position) const = 0;

    // --- events out ---
    [[nodiscard]] virtual std::optional<GuiEvent_t> nextEvent() = 0;

    // --- frame ---
    // Finished loads and hot reloads, timers (tooltips, caret blink), animations, bindings, styles, layout of dirty
    // roots, list rows. Then poll events, then draw().
    virtual void update(float dt) = 0;
    // One list per visible root (not drawnByHost), in priority order (lowest first), to IDraw2D::submit. The host
    // calls flush().
    virtual void draw() = 0;
    // The list of one root (visible or not), to IDraw2D::submit: the host flushes it into its own texture.
    virtual void drawRoot(WidgetId_t root) = 0;
    [[nodiscard]] virtual GuiStats_t stats() const = 0;
};

inline constexpr char kGuiInterface[] = "Gui001";

namespace gui {

// The eased fraction of t (clamped to 0..1). Exact at the ends: ease(e, 0) == 0, ease(e, 1) == 1.
[[nodiscard]] inline float ease(const GuiEasing_t& easing, float t) {
    if (!(t > 0.0f)) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    glm::vec4 b = easing.bezier;
    switch (easing.ease) {
        case EGuiEase::kLinear: return t;
        case EGuiEase::kEaseIn: b = {0.42f, 0.0f, 1.0f, 1.0f}; break;
        case EGuiEase::kEaseOut: b = {0.0f, 0.0f, 0.58f, 1.0f}; break;
        case EGuiEase::kEaseInOut: b = {0.42f, 0.0f, 0.58f, 1.0f}; break;
        case EGuiEase::kCubicBezier: break;
    }
    // x(s) of the curve is monotonic for x1, x2 in 0..1: bisect for x(s) = t, then return y(s).
    const auto curve = [](float s, float p1, float p2) {
        const float u = 1.0f - s;
        return 3.0f * u * u * s * p1 + 3.0f * u * s * s * p2 + s * s * s;
    };
    const float x1 = std::clamp(b.x, 0.0f, 1.0f);
    const float x2 = std::clamp(b.z, 0.0f, 1.0f);
    float lo = 0.0f;
    float hi = 1.0f;
    for (int i = 0; i < 30; ++i) {
        const float mid = (lo + hi) * 0.5f;
        if (curve(mid, x1, x2) < t) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return curve((lo + hi) * 0.5f, b.y, b.w);
}

// Edge detection for feedInput, owned by the caller (one per IGui).
struct InputState_t {
    glm::vec2 mouse{-1.0f};
    std::array<bool, 3> buttons{};  // left, right, middle
    std::array<bool, 6> pad{};      // up, down, left, right, activate, cancel (first gamepad: d-pad / left stick, south, east)
};

// Wires one frame of platform input into the GUI without SDL: mouse position and buttons, wheel, typed text, keys by
// name (with Shift / Ctrl or Cmd / Alt), and the first gamepad's d-pad, left stick, south (activate) and east (cancel)
// as navigation. Call it after IPlatform::pollEvents(), before IGui::update(). Key repeat is not seen through
// keyPressedByName (held keys do not repeat), and IME composition is not fed (the host calls textComposition).
inline void feedInput(IGui& gui, IPlatform& platform, const PlatformEvents_t& events, InputState_t& state) {
    const glm::vec2 mouse = platform.mousePosition();
    if (mouse != state.mouse) {
        state.mouse = mouse;
        gui.pointerMove(mouse);
    }
    constexpr std::array<const char*, 3> kMouse{"Mouse1", "Mouse2", "Mouse3"};
    for (std::size_t i = 0; i < kMouse.size(); ++i) {
        const bool down = platform.keyDownByName(kMouse[i]);
        if (down != state.buttons[i]) {
            state.buttons[i] = down;
            gui.pointerButton(static_cast<EGuiPointerButton>(i), down);
        }
    }
    if (events.wheel.x != 0.0f || events.wheel.y != 0.0f) {
        gui.wheel(events.wheel);
    }
    const bool mac = platform.platform() == EPlatform::kMacOS;
    GuiModifiers_t modifiers = 0;
    if (platform.keyDownByName("Left Shift") || platform.keyDownByName("Right Shift")) {
        modifiers |= kGuiModShift;
    }
    if (mac ? (platform.keyDownByName("Left GUI") || platform.keyDownByName("Right GUI"))
            : (platform.keyDownByName("Left Ctrl") || platform.keyDownByName("Right Ctrl"))) {
        modifiers |= kGuiModShortcut;
    }
    if (platform.keyDownByName("Left Alt") || platform.keyDownByName("Right Alt")) {
        modifiers |= kGuiModAlt;
    }
    struct Key_t {
        const char* name;
        EGuiKey key;
    };
    constexpr std::array<Key_t, 18> kKeys{{{"Tab", EGuiKey::kTab}, {"Return", EGuiKey::kEnter}, {"Escape", EGuiKey::kEscape},
                                           {"Space", EGuiKey::kSpace}, {"Backspace", EGuiKey::kBackspace},
                                           {"Delete", EGuiKey::kDelete}, {"Left", EGuiKey::kLeft}, {"Right", EGuiKey::kRight},
                                           {"Up", EGuiKey::kUp}, {"Down", EGuiKey::kDown}, {"Home", EGuiKey::kHome},
                                           {"End", EGuiKey::kEnd}, {"PageUp", EGuiKey::kPageUp}, {"PageDown", EGuiKey::kPageDown},
                                           {"A", EGuiKey::kA}, {"C", EGuiKey::kC}, {"V", EGuiKey::kV}, {"X", EGuiKey::kX}}};
    for (const Key_t& k : kKeys) {
        if (platform.keyPressedByName(k.name)) {
            gui.key(k.key, true, modifiers);
        }
    }
    if (!events.text.empty()) {
        gui.textInput(events.text);
    }
    std::array<bool, 6> pad{};
    const std::vector<GamepadId_t> pads = platform.gamepads();
    if (!pads.empty()) {
        const GamepadId_t g = pads.front();
        const float x = platform.gamepadAxis(g, EGamepadAxis::kLeftX);
        const float y = platform.gamepadAxis(g, EGamepadAxis::kLeftY);
        // A stick direction stays held until it falls back under 0.3 (no flicker around one threshold).
        const auto stick = [](float v, bool was) { return was ? v > 0.3f : v > 0.6f; };
        pad[0] = platform.gamepadButton(g, EGamepadButton::kDpadUp) || stick(-y, state.pad[0]);
        pad[1] = platform.gamepadButton(g, EGamepadButton::kDpadDown) || stick(y, state.pad[1]);
        pad[2] = platform.gamepadButton(g, EGamepadButton::kDpadLeft) || stick(-x, state.pad[2]);
        pad[3] = platform.gamepadButton(g, EGamepadButton::kDpadRight) || stick(x, state.pad[3]);
        pad[4] = platform.gamepadButton(g, EGamepadButton::kSouth);
        pad[5] = platform.gamepadButton(g, EGamepadButton::kEast);
    }
    constexpr std::array<EGuiNav, 6> kNav{EGuiNav::kUp, EGuiNav::kDown, EGuiNav::kLeft, EGuiNav::kRight, EGuiNav::kActivate,
                                          EGuiNav::kCancel};
    for (std::size_t i = 0; i < pad.size(); ++i) {
        if (pad[i] && !state.pad[i]) {
            gui.navigate(kNav[i]);
        }
        state.pad[i] = pad[i];
    }
}

[[nodiscard]] constexpr GuiLength_t dp(float value) { return GuiLength_t{.value = value, .unit = EGuiUnit::kDp}; }
[[nodiscard]] constexpr GuiLength_t percent(float value) { return GuiLength_t{.value = value, .unit = EGuiUnit::kPercent}; }
[[nodiscard]] constexpr GuiLength_t autoLength() { return GuiLength_t{.unit = EGuiUnit::kAuto}; }
[[nodiscard]] constexpr GuiLength_t sizeVar(std::string_view name) { return GuiLength_t{.unit = EGuiUnit::kDp, .var = name}; }
[[nodiscard]] constexpr GuiColor_t rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) { return GuiColor_t{.rgba = packColor(r, g, b, a)}; }
[[nodiscard]] constexpr GuiColor_t colorVar(std::string_view name) { return GuiColor_t{.var = name}; }
[[nodiscard]] constexpr GuiEdges_t edges(GuiLength_t all) { return GuiEdges_t{all, all, all, all}; }
[[nodiscard]] constexpr GuiEdges_t edges(GuiLength_t vertical, GuiLength_t horizontal) {
    return GuiEdges_t{horizontal, vertical, horizontal, vertical};
}
[[nodiscard]] constexpr GuiEdges_t edges(GuiLength_t left, GuiLength_t top, GuiLength_t right, GuiLength_t bottom) {
    return GuiEdges_t{left, top, right, bottom};
}
}  // namespace gui

}  // namespace zigzag
