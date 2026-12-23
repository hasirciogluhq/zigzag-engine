#pragma once

#include "engine/interface/i_files.hpp"
#include "engine/interface/i_gui.hpp"

#include <array>
#include <utility>
#include <deque>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <glm/mat3x3.hpp>

// Internal to gui.dll. Yoga stays in the .cpp files: a node is an opaque pointer here.
struct YGNode;

namespace zigzag::gui {

inline constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();
inline constexpr std::size_t kMaxClasses = 8;

// gui_files.cpp: a parsed widget of a screen file, and the result of a load job.
struct ScreenNode_t;
struct LoadResult_t;

// A length with its theme variable already looked up by index (0 = none, else themeSizes[var - 1]).
struct Len_t {
    float value = 0.0f;
    EGuiUnit unit = EGuiUnit::kUndefined;
    uint16_t var = 0;
    friend bool operator==(const Len_t&, const Len_t&) = default;
};

struct Col_t {
    uint32_t rgba = 0;
    uint16_t var = 0;  // 0 = none, else themeColors[var - 1]
    friend bool operator==(const Col_t&, const Col_t&) = default;
};

struct Edges_t {
    std::array<Len_t, 4> edge{};  // left, top, right, bottom
};

// GuiStyle_t with names interned. Also the resolved style of a widget (then every var is 0).
struct Style_t {
    std::optional<Len_t> width, height, minWidth, minHeight, maxWidth, maxHeight;
    std::optional<Edges_t> margin, padding;
    std::optional<EGuiFlexDirection> flexDirection;
    std::optional<EGuiWrap> flexWrap;
    std::optional<float> flexGrow, flexShrink;
    std::optional<Len_t> flexBasis;
    std::optional<Len_t> gap;
    std::optional<EGuiJustify> justify;
    std::optional<EGuiAlign> alignItems, alignSelf, alignContent;
    std::optional<EGuiPosition> position;
    std::optional<Edges_t> inset;
    std::optional<bool> clip;

    std::optional<Col_t> background;
    std::optional<Len_t> borderWidth;
    std::optional<Col_t> borderColor;
    std::optional<Len_t> cornerRadius;
    std::optional<GuiImage_t> image;
    std::optional<Col_t> imageTint;
    std::optional<float> opacity;

    std::optional<uint16_t> font;  // index into fontNames
    std::optional<Len_t> fontSize;
    std::optional<Col_t> textColor;
    std::optional<EGuiTextAlign> textAlign;
    std::optional<bool> textWrap;
    std::optional<float> lineHeight;
    std::optional<bool> ellipsis;

    std::optional<GuiTransform_t> transform;
    uint32_t transitions = 0;  // index + 1 into CGuiAnimations::m_transitionSets, 0 = none
};

// Bits of Widget_t::flags.
enum EWidgetFlag : uint32_t {
    kFlagVisible = 1u << 0,
    kFlagEnabled = 1u << 1,
    kFlagHitTest = 1u << 2,
    kFlagFocusable = 1u << 3,
    kFlagNotify = 1u << 4,
    kFlagChecked = 1u << 5,
    kFlagStyleDirty = 1u << 6,  // resolve again in the next update
    kFlagListRow = 1u << 7,     // made by a list
    kFlagOverlay = 1u << 8,     // drawn and hit last, unclipped (an open tooltip)
    kFlagAnimated = 1u << 9,    // has transition tracks or playing keyframe animations (CGuiAnimations)
    kFlagBound = 1u << 10,      // has bindings (CGuiBindings)
    kFlagResolved = 1u << 11,   // resolved at least once (transitions start only after that)
    kFlagNavWrap = 1u << 12,    // directional navigation wraps inside this container
};

// The per-state bits of a widget (EGuiState as bit index).
[[nodiscard]] constexpr uint8_t stateBit(EGuiState state) { return static_cast<uint8_t>(1u << static_cast<uint8_t>(state)); }

// Everything a widget is. Flat array indexed by WidgetId_t::index; freed slots are reused with a new generation.
struct Widget_t {
    uint32_t generation = 1;
    bool alive = false;
    EWidget type = EWidget::kPanel;
    uint32_t flags = 0;
    uint8_t states = 0;  // stateBit(...) set: hover, pressed, focused, checked, disabled (normal is implicit)

    uint32_t parent = kNone;
    uint32_t firstChild = kNone;
    uint32_t lastChild = kNone;
    uint32_t prev = kNone;
    uint32_t next = kNone;
    uint32_t childCount = 0;
    uint32_t root = kNone;  // index of the root widget

    YGNode* node = nullptr;
    bool measured = false;  // the Yoga node has a measure function (text, no children)

    std::string name;
    std::string text;
    std::string textKey;  // "#key" the text was translated from (empty: plain text)
    uint64_t userData = 0;

    std::array<uint32_t, kGuiStateCount> ownStyle{};  // index + 1 into CGui::m_styles, 0 = none
    std::array<uint16_t, kMaxClasses> classes{};      // index into CGui::m_classes
    uint8_t classCount = 0;
    Style_t resolved;

    Draw2DRect_t rect;  // absolute, target pixels, after scroll offsets

    // Data of the value widgets.
    float value = 0.0f;
    float minimum = 0.0f;
    float maximum = 1.0f;
    float step = 0.0f;
    int64_t selected = -1;
    uint32_t group = 0;
    glm::vec2 scroll{0.0f};
    glm::vec2 content{0.0f};  // size of the children (scroll views, lists), pixels

    uint32_t extra = kNone;  // index into CGui::m_extras (lists, inputs, dropdowns, tabs, custom, roots)
    float hoverTime = 0.0f;  // tooltips
};

// Per-type data that most widgets do not need.
struct Extra_t {
    bool used = false;
    // list
    int64_t rowCount = 0;
    float rowHeight = 0.0f;  // dp
    GuiRowBindFn bind = nullptr;
    void* bindUser = nullptr;
    std::vector<uint32_t> rows;           // row widgets (visible ones)
    std::vector<uint32_t> spareRows;      // hidden, ready for reuse
    bool rebindAll = false;
    int64_t first = -1;  // visible data rows [first, last) as of the last update
    int64_t last = -1;
    // text input
    uint32_t anchor = 0;
    uint32_t caret = 0;
    uint32_t maxLength = 0;
    bool password = false;
    std::string placeholder;
    std::string composition;
    uint32_t compositionCursor = 0;
    float textScroll = 0.0f;  // pixels the text is moved left so the caret stays visible
    // dropdown / tabs
    std::vector<std::string> items;
    std::vector<std::string> itemSources;  // as given ("#key" items are translated into items)
    bool open = false;
    int64_t hoverItem = -1;
    // grid
    uint32_t columns = 1;
    // custom
    GuiCustomDrawFn draw = nullptr;
    void* drawUser = nullptr;
    // drag and drop (any widget)
    std::string dragType;  // empty: not a drag source
    uint64_t dragPayload = 0;
    std::vector<std::string> dropTypes;
    // list built from a screen file: the template every new row is built from (keeps its file alive)
    std::shared_ptr<const ScreenNode_t> rowTemplate;
};

struct Root_t {
    uint32_t widget = kNone;
    glm::vec2 size{0.0f};
    float scale = 1.0f;
    glm::vec2 designSize{0.0f};
    int priority = 0;
    bool visible = true;
    bool drawnByHost = false;
    bool transformed = false;
    glm::mat3 transform{1.0f};  // root space -> target pixels
    bool layoutDirty = true;
    bool rectsDirty = true;
    bool drawDirty = true;
    bool stylesDirty = true;
    std::vector<Draw2DVertex_t> vertices;
    std::vector<uint32_t> indices;
    std::vector<Draw2DCommand_t> commands;
    uint32_t glyphs = 0;
};

struct Class_t {
    std::string name;
    std::array<uint32_t, kGuiStateCount> style{};  // index + 1 into m_styles
};

// ---- animation (gui_animation.cpp) ----

// A property as numbers: colours as four channels 0..255, lengths as value + unit, edges as four values + units,
// a transform as translate x / y, scale x / y, rotate.
struct AnimValue_t {
    std::array<float, 6> v{};
    std::array<EGuiUnit, 4> unit{};
    friend bool operator==(const AnimValue_t&, const AnimValue_t&) = default;
};

// One property of one widget moving from -> to (a transition).
struct Track_t {
    uint32_t widget = kNone;
    EGuiProperty property = EGuiProperty::kOpacity;
    AnimValue_t from;
    AnimValue_t to;
    float time = 0.0f;
    float delay = 0.0f;
    float duration = 0.0f;
    GuiEasing_t easing;
    bool finished = false;  // shows `to` for one more resolve, then removed
};

struct Animation_t {
    std::string name;
    std::vector<float> times;    // sorted
    std::vector<Style_t> keys;   // parallel to times
    uint32_t properties = 0;     // bit per EGuiProperty set in any key
};

struct Playing_t {
    uint32_t widget = kNone;
    uint32_t animation = 0;  // index into m_animations
    GuiPlay_t play;
    float time = 0.0f;
};

// ---- data binding (gui_binding.cpp) ----

struct Model_t {
    std::string name;
    std::vector<std::string> keys;
    std::vector<GuiValue_t> values;     // parallel to keys (a key bound before it was set holds false)
    std::vector<uint64_t> versions;     // parallel to keys; 0 = never set
    int64_t rowCount = -1;              // >= 0: an array model
    uint64_t rowCountVersion = 0;
    std::vector<std::vector<GuiValue_t>> rows;  // [row][key]
    std::vector<std::vector<uint64_t>> rowVersions;
};

struct Binding_t {
    uint32_t widget = kNone;
    EGuiBind what = EGuiBind::kText;
    uint32_t model = 0;  // index into m_models
    uint32_t key = 0;    // index into the model's keys
    std::string format;
    uint64_t applied = 0;  // the version written last
    int64_t row = -2;      // the data row it showed last (-1: not in a row)
};

struct Theme_t {
    std::string name;
    std::vector<std::pair<std::string, uint32_t>> colors;
    std::vector<std::pair<std::string, float>> sizes;
};

struct Neighbor_t {
    uint32_t widget = kNone;
    EGuiNav direction = EGuiNav::kUp;
    WidgetId_t other;
};

// ---- files (gui_files.cpp) ----

struct Request_t {
    uint32_t id = 0;
    std::string path;
    bool sheetOnly = false;
    WidgetId_t parent;
    WidgetId_t top;                   // what it built
    std::vector<std::string> files;   // the screen file and its style sheets, as read last
    std::vector<WatchId_t> watches;
    uint32_t ticket = 0;              // the newest load job; older results are dropped
    bool loaded = false;              // built once (a later success is a hot reload)
};

// One kind of widget: a table of functions instead of a class hierarchy. Null entries do nothing.
class CGui;
struct WidgetType_t {
    bool focusable = false;
    bool interactive = false;  // takes pointer presses (a press on a child goes to the nearest interactive ancestor)
    bool hasText = false;      // measures its text when it has no children
    bool drawsParts = false;   // background / border colour its parts (track, box) instead of the whole box
    void (*defaults)(Style_t& style, uint8_t states) = nullptr;
    void (*pointerDown)(CGui& gui, uint32_t widget, glm::vec2 point) = nullptr;
    void (*pointerDrag)(CGui& gui, uint32_t widget, glm::vec2 point) = nullptr;
    void (*pointerUp)(CGui& gui, uint32_t widget, glm::vec2 point, bool inside) = nullptr;
    bool (*key)(CGui& gui, uint32_t widget, EGuiKey key, GuiModifiers_t modifiers) = nullptr;
    void (*draw)(CGui& gui, uint32_t widget) = nullptr;  // content after background / border
};

[[nodiscard]] const WidgetType_t& widgetType(EWidget type);

// Drawing state while a root's list is built.
struct DrawState_t {
    Root_t* root = nullptr;
    Draw2DRect_t scissor{};  // width <= 0: none
    Draw2DRect_t clip{};
    float clipRadius = 0.0f;
    float opacity = 1.0f;
    bool transformed = false;
    glm::mat3 transform{1.0f};  // layout space -> target pixels (root and widget transforms)
};

struct AtlasPage_t {
    Draw2DTexture_t texture = kNoDraw2DTexture;
    EDraw2DMode mode = EDraw2DMode::kAlpha;
    uint32_t version = 0;  // the TextAtlasPage_t::version last uploaded
};

// The three parts of CGui with a state of their own. CGui owns one of each and passes itself in; none keeps a pointer
// back. Widgets are indices, entries are flat arrays searched only for widgets flagged kFlagAnimated / kFlagBound.

// Transitions and keyframe animations (gui_animation.cpp).
class CGuiAnimations {
public:
    void define(CGui& gui, std::string_view name, std::span<const GuiKeyframe_t> keys);
    [[nodiscard]] bool play(CGui& gui, WidgetId_t widget, std::string_view name, const GuiPlay_t& play);
    void stop(CGui& gui, WidgetId_t widget, std::string_view name);
    [[nodiscard]] bool animating(const CGui& gui, WidgetId_t widget) const;

    [[nodiscard]] uint32_t addTransitions(std::span<const GuiTransition_t> transitions);  // -> Style_t::transitions
    [[nodiscard]] std::span<const GuiTransition_t> transitions(uint32_t set) const;        // empty for 0

    void advance(CGui& gui, float dt);
    // old: what was shown; s: the new resolved style, becomes what is shown (transitions and keyframes on top).
    void apply(CGui& gui, uint32_t widget, const Style_t& old, Style_t& s);
    void dropFinishedTracks();
    void forget(uint32_t widget);  // the widget is destroyed
    void clear();
    [[nodiscard]] uint32_t running() const { return static_cast<uint32_t>(m_tracks.size() + m_playing.size()); }

private:
    std::vector<std::vector<GuiTransition_t>> m_transitionSets;  // Style_t::transitions points here
    std::vector<Track_t> m_tracks;
    std::vector<Animation_t> m_animations;
    std::vector<Playing_t> m_playing;
};

// Models, the bindings to them, and the translation of "#key" texts (gui_binding.cpp).
class CGuiBindings {
public:
    void setValue(std::string_view model, std::string_view key, const GuiValue_t& value);
    [[nodiscard]] std::optional<GuiValue_t> modelValue(std::string_view model, std::string_view key) const;
    void setRowCount(std::string_view model, int64_t count);
    void setRowValue(std::string_view model, int64_t row, std::string_view key, const GuiValue_t& value);
    [[nodiscard]] std::optional<GuiValue_t> rowValue(std::string_view model, int64_t row, std::string_view key) const;

    [[nodiscard]] bool bind(CGui& gui, WidgetId_t widget, EGuiBind what, std::string_view model, std::string_view key,
                            std::string_view format);
    void unbind(const CGui& gui, WidgetId_t widget, EGuiBind what);
    void writeBack(const CGui& gui, uint32_t widget, EGuiBind what);
    void forget(uint32_t widget);  // the widget is destroyed

    [[nodiscard]] bool dirty() const { return m_dirty; }
    void markDirty() { m_dirty = true; }
    [[nodiscard]] uint32_t apply(CGui& gui);  // how many bindings were written

    void setTranslate(GuiTranslateFn fn, void* user);
    [[nodiscard]] std::string translated(std::string_view text) const;  // "#key" -> the game's text
    void retranslateFormats();
    void clear();

private:
    std::vector<Model_t> m_models;
    std::vector<Binding_t> m_bindings;
    uint64_t m_valueVersion = 0;  // stamps every model change
    bool m_dirty = false;
    GuiTranslateFn m_translate = nullptr;
    void* m_translateUser = nullptr;
};

// Screen files and style sheets: requests, load jobs, hot reload (gui_files.cpp).
class CGuiFiles {
public:
    [[nodiscard]] uint32_t loadScreen(const CGui& gui, std::string_view path, WidgetId_t parent);
    [[nodiscard]] uint32_t loadStyleSheet(std::string_view path);
    [[nodiscard]] WidgetId_t screenWidget(uint32_t request) const;
    void unload(CGui& gui, uint32_t request);
    void pump(CGui& gui);  // finished loads, watched file changes
    void setHotReload(bool on) { m_hotReload = on; }
    void clear();  // stops watching; jobs still running are dropped when they finish

private:
    void startLoad(Request_t& request);
    void applyLoad(CGui& gui, const std::shared_ptr<LoadResult_t>& result);

    std::vector<Request_t> m_requests;
    std::vector<std::shared_ptr<LoadResult_t>> m_loaded;  // finished jobs, applied in pump()
    uint32_t m_nextRequest = 1;
    uint32_t m_epoch = 0;  // clear() moves it on: results of an older epoch are dropped
    bool m_hotReload = false;
};

class CGui final : public IGui {
public:
    ~CGui() override;

    bool initialize(const GuiDesc_t& desc) override;
    void shutdown() override;
    [[nodiscard]] const std::string& lastError() const override { return m_error; }

    WidgetId_t createRoot(const GuiRootDesc_t& desc) override;
    void setRootSize(WidgetId_t root, glm::vec2 size) override;
    void setRootScale(WidgetId_t root, float scale, glm::vec2 designSize) override;
    void setRootVisible(WidgetId_t root, bool visible) override;
    void setRootPriority(WidgetId_t root, int priority) override;
    [[nodiscard]] float rootScale(WidgetId_t root) const override;
    void setRootTransform(WidgetId_t root, const glm::mat3x2& transform) override;

    WidgetId_t create(EWidget type, WidgetId_t parent) override;
    void destroy(WidgetId_t widget) override;
    bool reparent(WidgetId_t widget, WidgetId_t parent) override;
    void setOrder(WidgetId_t widget, uint32_t order) override;
    [[nodiscard]] bool alive(WidgetId_t widget) const override;
    [[nodiscard]] EWidget typeOf(WidgetId_t widget) const override;
    [[nodiscard]] WidgetId_t parentOf(WidgetId_t widget) const override;
    [[nodiscard]] WidgetId_t rootOf(WidgetId_t widget) const override;
    [[nodiscard]] uint32_t childCount(WidgetId_t widget) const override;
    [[nodiscard]] WidgetId_t child(WidgetId_t widget, uint32_t index) const override;
    void setName(WidgetId_t widget, std::string_view name) override;
    [[nodiscard]] std::string_view nameOf(WidgetId_t widget) const override;
    [[nodiscard]] WidgetId_t find(std::string_view name, WidgetId_t within) const override;
    void setUserData(WidgetId_t widget, uint64_t userData) override;
    [[nodiscard]] uint64_t userData(WidgetId_t widget) const override;
    void setVisible(WidgetId_t widget, bool visible) override;
    [[nodiscard]] bool visible(WidgetId_t widget) const override;
    void setEnabled(WidgetId_t widget, bool enabled) override;
    [[nodiscard]] bool enabled(WidgetId_t widget) const override;
    void setHitTestable(WidgetId_t widget, bool hitTestable) override;
    void setFocusable(WidgetId_t widget, bool focusable) override;
    void setNotify(WidgetId_t widget, bool notify) override;
    void markDirty(WidgetId_t widget) override;

    void registerFamily(std::string_view name, FamilyId_t family) override;
    void setStyle(WidgetId_t widget, const GuiStyle_t& style, EGuiState state) override;
    void clearStyle(WidgetId_t widget) override;
    void defineClass(std::string_view name, const GuiStyle_t& style, EGuiState state) override;
    bool addClass(WidgetId_t widget, std::string_view name) override;
    void removeClass(WidgetId_t widget, std::string_view name) override;
    [[nodiscard]] bool hasClass(WidgetId_t widget, std::string_view name) const override;
    void setThemeColor(std::string_view name, uint32_t rgba) override;
    void setThemeSize(std::string_view name, float dp) override;
    [[nodiscard]] GuiStyle_t resolvedStyle(WidgetId_t widget) const override;
    [[nodiscard]] bool inState(WidgetId_t widget, EGuiState state) const override;

    void defineThemeColor(std::string_view theme, std::string_view name, uint32_t rgba) override;
    void defineThemeSize(std::string_view theme, std::string_view name, float dp) override;
    bool setTheme(std::string_view theme) override;
    [[nodiscard]] std::string_view theme() const override { return m_theme; }

    void defineAnimation(std::string_view name, std::span<const GuiKeyframe_t> keys) override;
    bool playAnimation(WidgetId_t widget, std::string_view name, const GuiPlay_t& play) override;
    void stopAnimation(WidgetId_t widget, std::string_view name) override;
    [[nodiscard]] bool animating(WidgetId_t widget) const override;

    void setValue(std::string_view model, std::string_view key, const GuiValue_t& value) override;
    [[nodiscard]] std::optional<GuiValue_t> modelValue(std::string_view model, std::string_view key) const override;
    void setRowCount(std::string_view model, int64_t count) override;
    void setRowValue(std::string_view model, int64_t row, std::string_view key, const GuiValue_t& value) override;
    [[nodiscard]] std::optional<GuiValue_t> rowValue(std::string_view model, int64_t row, std::string_view key) const override;
    bool bind(WidgetId_t widget, EGuiBind what, std::string_view model, std::string_view key, std::string_view format) override;
    void unbind(WidgetId_t widget, EGuiBind what) override;

    void setTranslate(GuiTranslateFn fn, void* user) override;
    void retranslate() override;

    uint32_t loadScreen(std::string_view path, WidgetId_t parent) override;
    uint32_t loadStyleSheet(std::string_view path) override;
    [[nodiscard]] WidgetId_t screenWidget(uint32_t request) const override;
    void unloadScreen(uint32_t request) override;

    [[nodiscard]] Draw2DRect_t layoutOf(WidgetId_t widget) const override;

    void setText(WidgetId_t widget, std::string_view utf8) override;
    [[nodiscard]] std::string_view text(WidgetId_t widget) const override;
    void setChecked(WidgetId_t widget, bool checked) override;
    [[nodiscard]] bool checked(WidgetId_t widget) const override;
    void setGroup(WidgetId_t radio, uint32_t group) override;
    void setRange(WidgetId_t widget, float minimum, float maximum, float step) override;
    void setValue(WidgetId_t widget, float value) override;
    [[nodiscard]] float value(WidgetId_t widget) const override;
    void setItems(WidgetId_t dropdown, std::span<const std::string_view> items) override;
    void setSelected(WidgetId_t widget, int64_t index) override;
    [[nodiscard]] int64_t selected(WidgetId_t widget) const override;
    [[nodiscard]] bool dropdownOpen(WidgetId_t dropdown) const override;
    WidgetId_t addTab(WidgetId_t tabs, std::string_view label) override;
    void setGridColumns(WidgetId_t grid, uint32_t columns) override;
    void setScroll(WidgetId_t widget, glm::vec2 offset) override;
    [[nodiscard]] glm::vec2 scroll(WidgetId_t widget) const override;
    void setListRows(WidgetId_t list, int64_t count, float rowHeight) override;
    void setRowBinder(WidgetId_t list, GuiRowBindFn bind, void* user) override;
    void refreshList(WidgetId_t list) override;
    [[nodiscard]] int64_t rowIndexOf(WidgetId_t row) const override;
    void setMaxLength(WidgetId_t input, uint32_t codepoints) override;
    void setPassword(WidgetId_t input, bool password) override;
    void setPlaceholder(WidgetId_t input, std::string_view utf8) override;
    void setSelection(WidgetId_t input, uint32_t anchor, uint32_t caret) override;
    [[nodiscard]] glm::uvec2 selection(WidgetId_t input) const override;
    void setCustomDraw(WidgetId_t widget, GuiCustomDrawFn draw, void* user) override;

    void pointerMove(glm::vec2 position) override;
    void pointerButton(EGuiPointerButton button, bool down) override;
    void wheel(glm::vec2 delta) override;
    void key(EGuiKey key, bool down, GuiModifiers_t modifiers) override;
    void textInput(std::string_view utf8) override;
    void textComposition(std::string_view utf8, uint32_t cursor) override;
    void pointerMoveInRoot(WidgetId_t root, glm::vec2 position) override;
    void navigate(EGuiNav nav) override;
    void setNeighbor(WidgetId_t widget, EGuiNav direction, WidgetId_t other) override;
    void setNavWrap(WidgetId_t container, bool wrap) override;
    [[nodiscard]] bool wantsMouse() const override;
    [[nodiscard]] bool wantsKeyboard() const override;
    void setFocus(WidgetId_t widget) override;
    [[nodiscard]] WidgetId_t focused() const override;
    [[nodiscard]] WidgetId_t hovered() const override;
    [[nodiscard]] WidgetId_t hitTest(glm::vec2 position) const override;

    void setDragSource(WidgetId_t widget, std::string_view type, uint64_t payload) override;
    void setDropTypes(WidgetId_t widget, std::span<const std::string_view> types) override;
    void setDragVisual(WidgetId_t visual) override;
    [[nodiscard]] bool dragging() const override { return m_dragSource != kNone; }
    void cancelDrag() override;

    [[nodiscard]] std::string describe(WidgetId_t widget) const override;
    [[nodiscard]] WidgetId_t widgetAt(glm::vec2 position) const override;

    std::optional<GuiEvent_t> nextEvent() override;

    void update(float dt) override;
    void draw() override;
    void drawRoot(WidgetId_t root) override;
    [[nodiscard]] GuiStats_t stats() const override { return m_stats; }

    // ---- shared by the implementation files (not part of IGui) ----
    // tree (gui_tree.cpp)
    [[nodiscard]] uint32_t resolve(WidgetId_t id) const;  // kNone if stale
    [[nodiscard]] WidgetId_t idOf(uint32_t index) const;
    [[nodiscard]] Widget_t& at(uint32_t index) { return m_widgets[index]; }
    [[nodiscard]] const Widget_t& at(uint32_t index) const { return m_widgets[index]; }
    [[nodiscard]] Root_t* rootState(uint32_t widget);
    [[nodiscard]] Extra_t& extra(uint32_t widget);  // made on first use
    [[nodiscard]] uint32_t createWidget(EWidget type, uint32_t parent);
    void destroyWidget(uint32_t widget);
    void markLayout(uint32_t widget);  // layout (and drawing) of its root must be redone
    void markDraw(uint32_t widget);
    void markStyle(uint32_t widget);   // resolve again (and its subtree: text inherits)
    void setState(uint32_t widget, EGuiState state, bool on);
    [[nodiscard]] float scaleOf(uint32_t widget) const;  // dp -> pixels of its root
    [[nodiscard]] float px(const Len_t& length, float scale) const;  // kDp / theme var -> pixels
    [[nodiscard]] uint32_t color(const std::optional<Col_t>& c, uint32_t fallback) const;
    void pushEvent(GuiEvent_t event, uint32_t widget);
    void pushEvent(GuiEvent_t event);  // as it is (screen loads: no widget's name or user data)
    [[nodiscard]] bool isAncestor(uint32_t ancestor, uint32_t widget) const;  // or equal
    [[nodiscard]] bool effectivelyVisible(uint32_t widget) const;
    [[nodiscard]] bool effectivelyEnabled(uint32_t widget) const;

    // styles (gui_tree.cpp)
    void resolveStyles(Root_t& root);
    void resolveVars(Style_t& style) const;  // theme variables -> values
    [[nodiscard]] Style_t intern(const GuiStyle_t& style);
    [[nodiscard]] GuiStyle_t publish(const Style_t& style) const;
    void markAllStyles();
    void resetClass(std::string_view name);  // clears every state of a class (a reloaded style sheet defines it anew)
    [[nodiscard]] bool classExists(std::string_view name) const;
    [[nodiscard]] bool themeExists(std::string_view name) const;

    // binding and text sources (gui_binding.cpp)
    void writeBack(uint32_t widget, EGuiBind what);  // a two-way widget changed by the user
    void setTextInternal(uint32_t widget, std::string_view utf8);
    void setTextSource(uint32_t widget, std::string_view utf8);  // setText: "#key" handling, then setTextInternal

    // files (gui_files.cpp)
    void buildRow(uint32_t row, const ScreenNode_t& node);  // a list row from its template

    // transforms (gui_draw.cpp)
    [[nodiscard]] glm::mat3 widgetTransform(uint32_t widget) const;  // identity when its style has none
    [[nodiscard]] glm::mat3 rootTransformOf(uint32_t widget) const;  // of the widget's root
    // A point in root space -> the widget's layout space (through the transforms of its ancestors and itself).
    [[nodiscard]] glm::vec2 toLocal(uint32_t widget, glm::vec2 rootPoint) const;
    // The pointer in the root space of the widget's root.
    [[nodiscard]] glm::vec2 pointerInRoot(uint32_t widget) const;
    // The pointer in the widget's own layout space.
    [[nodiscard]] glm::vec2 pointerIn(uint32_t widget) const { return toLocal(widget, pointerInRoot(widget)); }
    [[nodiscard]] Draw2DRect_t screenRect(const Draw2DRect_t& rect) const;  // bounds under m_draw.transform

    // layout (gui_layout.cpp)
    void createNode(uint32_t widget);
    void destroyNode(uint32_t widget);
    void attachNode(uint32_t widget);  // inserts the widget's node into its parent's at its sibling position
    void detachNode(uint32_t widget);
    void syncMeasure(uint32_t widget);  // measure function on / off (text widgets without children)
    void applyLayoutStyle(uint32_t widget);
    void layoutRoot(Root_t& root);
    void computeRects(uint32_t widget, glm::vec2 parentOrigin);
    [[nodiscard]] glm::vec2 measureText(uint32_t widget, float maxWidth, bool widthExact);

    // widgets (gui_widgets.cpp)
    [[nodiscard]] bool updateLists(Root_t& root);  // true: rows were placed or rebound
    [[nodiscard]] bool updateList(uint32_t list);
    void runBinds();
    [[nodiscard]] bool clampScrolls(Root_t& root);
    void clampScroll(uint32_t widget);
    void setValueInternal(uint32_t widget, float value, bool notify);
    void setCheckedInternal(uint32_t widget, bool checked, bool notify);
    void setSelectedInternal(uint32_t widget, int64_t index, bool notify);
    void scrollBy(uint32_t widget, glm::vec2 delta);
    void insertText(uint32_t input, std::string_view utf8);
    void deleteSelection(uint32_t input);
    [[nodiscard]] uint32_t tooltipOf(uint32_t widget) const;
    void updateTooltips(float dt);
    [[nodiscard]] Draw2DRect_t dropdownPopupRect(uint32_t dropdown) const;
    [[nodiscard]] float tabHeaderHeight(uint32_t tabs) const;
    [[nodiscard]] int64_t tabAt(uint32_t tabs, glm::vec2 point);
    [[nodiscard]] uint32_t caretFromPoint(uint32_t input, glm::vec2 point);
    void keepCaretVisible(uint32_t input);

    // input (gui_input.cpp)
    // point: target pixels, or root space of onlyRoot when it is set. any: hit-testable or not (the inspector).
    [[nodiscard]] uint32_t hitWidget(glm::vec2 point, uint32_t onlyRoot = kNone, bool any = false) const;
    [[nodiscard]] uint32_t interactiveAncestor(uint32_t widget) const;
    void focusWidget(uint32_t widget);
    void moveFocus(bool backwards);
    [[nodiscard]] uint32_t openModal(uint32_t root) const;  // topmost visible modal of a root
    void setClipboard(std::string_view text);
    [[nodiscard]] std::string clipboard() const;
    void pointerMoved();  // m_pointer / m_pointerRoot changed
    void revealWidget(uint32_t widget);  // scroll its scroll-view ancestors so it is inside them
    [[nodiscard]] uint32_t focusScope() const;
    [[nodiscard]] uint32_t spatialNeighbor(uint32_t from, EGuiNav direction) const;
    void startDrag();
    void updateDrag();
    void endDrag(bool drop);
    void resetCaret();  // the caret shows (typing, moving)

    // drawing (gui_draw.cpp)
    void buildList(Root_t& root);
    void drawWidget(uint32_t widget, DrawState_t state);
    void drawRect(const Draw2DRect_t& rect, uint32_t rgba, float radius);
    void drawBorder(const Draw2DRect_t& rect, float width, uint32_t rgba, float radius);
    void drawQuad(const Draw2DRect_t& rect, const Draw2DRect_t& uv, uint32_t rgba, Draw2DTexture_t texture,
                  EDraw2DMode mode);
    void drawImage(const Draw2DRect_t& rect, const GuiImage_t& image, uint32_t rgba, float scale);
    // Text in rect with the widget's resolved text style (wrapping / alignment / ellipsis inside rect.width).
    // centerVertically: in the middle of rect, else at its top.
    void drawText(uint32_t widget, std::string_view text, const Draw2DRect_t& rect, uint32_t rgba, bool centerVertically);
    [[nodiscard]] TextLayout_t layoutText(uint32_t widget, std::string_view text, float maxWidth);
    void drawLayout(const TextLayout_t& layout, glm::vec2 origin, uint32_t rgba);
    [[nodiscard]] Draw2DRect_t contentRect(uint32_t widget) const;  // rect without border and padding
    [[nodiscard]] float textWidth(uint32_t widget, std::string_view text);
    [[nodiscard]] float lineHeightOf(uint32_t widget);
    [[nodiscard]] FamilyId_t familyOf(uint32_t widget) const;
    // IText options from the widget's resolved text style. maxWidth 0: no limit.
    [[nodiscard]] LayoutOptions_t textOptions(uint32_t widget, float maxWidth) const;
    [[nodiscard]] uint32_t fade(uint32_t rgba) const;  // applies the current opacity
    void uploadAtlas();

    // Public: the widget type tables and the free functions of the .cpp files use these directly (no accessors in
    // between). Widgets themselves are reached through at().
    std::vector<Extra_t> m_extras;
    IText* m_text = nullptr;
    DrawState_t m_draw;
    glm::vec2 m_pointer{0.0f};  // target pixels, or root space of m_pointerRoot
    uint32_t m_hovered = kNone;
    uint32_t m_focused = kNone;
    uint32_t m_openDropdown = kNone;
    GuiModifiers_t m_modifiers = 0;
    std::vector<uint32_t> m_path;  // scratch: ancestors of a target (reused, no allocation per event)
    float m_caretBlink = 0.5f;     // seconds per phase, 0 = no blink
    float m_caretTime = 0.0f;
    bool m_caretOn = true;

private:
    CGuiAnimations m_animations;
    CGuiBindings m_bindings;
    CGuiFiles m_files;

    std::vector<Widget_t> m_widgets;
    std::vector<uint32_t> m_free;
    std::vector<uint32_t> m_freeExtras;
    std::vector<Root_t> m_roots;
    std::vector<Style_t> m_styles;
    std::vector<Class_t> m_classes;
    std::vector<std::string> m_themeColorNames;
    std::vector<uint32_t> m_themeColors;
    std::vector<std::string> m_themeSizeNames;
    std::vector<float> m_themeSizes;
    std::vector<std::string> m_fontNames;      // index 0 = the default family ("")
    std::vector<FamilyId_t> m_fontFamilies;    // parallel to m_fontNames; kNoFamily = not registered (default used)
    std::vector<Theme_t> m_themes;
    std::string m_theme;
    std::deque<GuiEvent_t> m_events;

    // navigation and drag and drop
    std::vector<Neighbor_t> m_neighbors;
    uint32_t m_dragCandidate = kNone;  // a drag source under a held press, not moved far enough yet
    uint32_t m_dragSource = kNone;
    uint32_t m_dropTarget = kNone;
    WidgetId_t m_dragVisual;
    glm::vec2 m_dragStart{0.0f};       // root space

    IDraw2D* m_draw2d = nullptr;
    IVars* m_vars = nullptr;
    IPlatform* m_platform = nullptr;
    std::string m_error;
    std::string m_clipboard;  // without a platform
    bool m_initialized = false;

    float m_guiScale = 1.0f;
    float m_tooltipDelay = 0.5f;
    bool m_debugBounds = false;

    // pointer
    uint32_t m_pointerRoot = kNone;  // pointerMoveInRoot: the only root that sees the pointer
    bool m_pointerKnown = false;
    uint32_t m_pressed = kNone;   // holds the pointer (capture) until release
    uint32_t m_pressTarget = kNone;
    glm::vec2 m_pressPoint{0.0f};
    glm::vec2 m_pressScroll{0.0f};
    uint32_t m_dragScroll = kNone;  // scroll view being dragged (content or its scroll bar thumb)
    bool m_dragThumb = false;
    uint32_t m_tooltipOwner = kNone;  // hovered widget (or ancestor) that has a tooltip child
    float m_tooltipTime = 0.0f;
    std::vector<uint32_t> m_lists;  // every list widget (virtualization runs over these only)
    struct Bind_t {
        uint32_t list = kNone;
        uint32_t row = kNone;
        int64_t index = 0;
        bool created = false;
    };
    std::vector<Bind_t> m_binds;  // scratch: rows to fill, run after the rows are placed

    // drawing
    std::vector<AtlasPage_t> m_atlas;
    uint32_t m_atlasGeneration = 0;
    bool m_textUsed = false;  // a text layout ran since the last atlas upload
    std::vector<uint32_t> m_order;  // scratch: roots by priority

    GuiStats_t m_stats;
};

// UTF-8 helpers (gui_widgets.cpp).
[[nodiscard]] uint32_t nextCodepoint(std::string_view text, uint32_t offset);
[[nodiscard]] uint32_t prevCodepoint(std::string_view text, uint32_t offset);
[[nodiscard]] uint32_t codepointCount(std::string_view text);

// Type names of screen files and describe() (gui_tree.cpp).
[[nodiscard]] std::string_view typeName(EWidget type);
[[nodiscard]] std::optional<EWidget> typeFromName(std::string_view name);
// "#key", but not "##literal" (gui_binding.cpp).
[[nodiscard]] bool isTextKey(std::string_view text);
// Property names of style sheets and describe() (gui_animation.cpp).
[[nodiscard]] std::string_view propertyName(EGuiProperty property);
[[nodiscard]] std::optional<EGuiProperty> propertyFromName(std::string_view name);

}  // namespace zigzag::gui
