#include "engine/gui/gui.hpp"

#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_platform.hpp"
#include "engine/interface/i_vars.hpp"

#include <algorithm>

// gui.dll: module entry, lifecycle, the widget tree, roots, styles, classes and theme variables.
namespace zigzag::gui {
namespace {

constexpr std::array<EGuiState, kGuiStateCount> kStateOrder{EGuiState::kNormal, EGuiState::kHover, EGuiState::kFocused,
                                                           EGuiState::kChecked, EGuiState::kPressed, EGuiState::kDisabled};

template <typename T>
void take(std::optional<T>& into, const std::optional<T>& from) {
    if (from.has_value()) {
        into = from;
    }
}

void merge(Style_t& into, const Style_t& from) {
    take(into.width, from.width);
    take(into.height, from.height);
    take(into.minWidth, from.minWidth);
    take(into.minHeight, from.minHeight);
    take(into.maxWidth, from.maxWidth);
    take(into.maxHeight, from.maxHeight);
    take(into.margin, from.margin);
    take(into.padding, from.padding);
    take(into.flexDirection, from.flexDirection);
    take(into.flexWrap, from.flexWrap);
    take(into.flexGrow, from.flexGrow);
    take(into.flexShrink, from.flexShrink);
    take(into.flexBasis, from.flexBasis);
    take(into.gap, from.gap);
    take(into.justify, from.justify);
    take(into.alignItems, from.alignItems);
    take(into.alignSelf, from.alignSelf);
    take(into.alignContent, from.alignContent);
    take(into.position, from.position);
    take(into.inset, from.inset);
    take(into.clip, from.clip);
    take(into.background, from.background);
    take(into.borderWidth, from.borderWidth);
    take(into.borderColor, from.borderColor);
    take(into.cornerRadius, from.cornerRadius);
    take(into.image, from.image);
    take(into.imageTint, from.imageTint);
    take(into.opacity, from.opacity);
    take(into.font, from.font);
    take(into.fontSize, from.fontSize);
    take(into.textColor, from.textColor);
    take(into.textAlign, from.textAlign);
    take(into.textWrap, from.textWrap);
    take(into.lineHeight, from.lineHeight);
    take(into.ellipsis, from.ellipsis);
    take(into.transform, from.transform);
    if (from.transitions != 0) {
        into.transitions = from.transitions;
    }
}

// Edges merge per edge: a later style that sets only `left` keeps the other three.
void mergeEdges(std::optional<Edges_t>& into, const std::optional<Edges_t>& from) {
    if (!from.has_value()) {
        return;
    }
    if (!into.has_value()) {
        into = from;
        return;
    }
    for (std::size_t i = 0; i < 4; ++i) {
        if (from->edge[i].unit != EGuiUnit::kUndefined) {
            into->edge[i] = from->edge[i];
        }
    }
}

void mergeStyle(Style_t& into, const Style_t& from) {
    std::optional<Edges_t> margin = into.margin;
    std::optional<Edges_t> padding = into.padding;
    std::optional<Edges_t> inset = into.inset;
    merge(into, from);
    mergeEdges(margin, from.margin);
    mergeEdges(padding, from.padding);
    mergeEdges(inset, from.inset);
    into.margin = margin;
    into.padding = padding;
    into.inset = inset;
}

[[nodiscard]] bool sameText(const Style_t& a, const Style_t& b) {
    return a.font == b.font && a.fontSize == b.fontSize && a.textColor == b.textColor && a.textAlign == b.textAlign &&
           a.textWrap == b.textWrap && a.lineHeight == b.lineHeight && a.ellipsis == b.ellipsis;
}

[[nodiscard]] uint16_t internName(std::vector<std::string>& names, std::string_view name) {
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (names[i] == name) {
            return static_cast<uint16_t>(i);
        }
    }
    names.emplace_back(name);
    return static_cast<uint16_t>(names.size() - 1);
}

}  // namespace

// No shutdown() here: at module unload draw2d may already be gone. The host calls shutdown().
CGui::~CGui() = default;

bool CGui::initialize(const GuiDesc_t& desc) {
    shutdown();
    if (desc.draw2d == nullptr || desc.text == nullptr) {
        m_error = "gui: draw2d and text are required";
        return false;
    }
    m_draw2d = desc.draw2d;
    m_text = desc.text;
    m_vars = desc.vars;
    m_platform = desc.platform;
    if (desc.defaultFamily == kNoFamily) {
        m_error = "gui: defaultFamily is required";
        return false;
    }
    m_fontNames.clear();
    m_fontFamilies.clear();
    m_fontNames.emplace_back();  // font index 0 = the default family
    m_fontFamilies.push_back(desc.defaultFamily);
    if (m_vars != nullptr) {
        m_vars->define({.name = "gui_scale", .description = "GUI size multiplier (dp -> pixels)", .defaultValue = 1.0f,
                        .flags = EVarFlags::kArchive, .minimum = 0.25f, .maximum = 4.0f});
        m_vars->define({.name = "gui_tooltip_delay", .description = "Seconds of hover before a tooltip shows",
                        .defaultValue = 0.5f, .flags = EVarFlags::kArchive, .minimum = 0.0f, .maximum = 10.0f});
        m_vars->define({.name = "gui_debug_bounds", .description = "Draw every widget's layout rectangle",
                        .defaultValue = false});
        m_vars->define({.name = "gui_caret_blink", .description = "Seconds the text caret stays on / off (0: no blink)",
                        .defaultValue = 0.5f, .flags = EVarFlags::kArchive, .minimum = 0.0f, .maximum = 5.0f});
        m_vars->define({.name = "gui_hot_reload", .description = "Rebuild GUI screens and style sheets when their files change",
                        .defaultValue = false});
        m_guiScale = m_vars->getFloat("gui_scale");
        m_tooltipDelay = m_vars->getFloat("gui_tooltip_delay");
        m_debugBounds = m_vars->getBool("gui_debug_bounds");
        m_caretBlink = m_vars->getFloat("gui_caret_blink");
        m_hotReload = m_vars->getBool("gui_hot_reload");
    }
    m_widgets.clear();
    m_widgets.emplace_back();  // index 0 is never handed out: a zero WidgetId_t is invalid twice over
    m_initialized = true;
    m_error.clear();
    return true;
}

void CGui::shutdown() {
    if (!m_initialized) {
        return;
    }
    while (!m_roots.empty()) {
        destroyWidget(m_roots.back().widget);
    }
    for (const AtlasPage_t& page : m_atlas) {
        m_draw2d->destroyTexture(page.texture);
    }
    m_atlas.clear();
    m_widgets.clear();
    m_free.clear();
    m_extras.clear();
    m_freeExtras.clear();
    m_styles.clear();
    m_classes.clear();
    m_themeColorNames.clear();
    m_themeColors.clear();
    m_themeSizeNames.clear();
    m_themeSizes.clear();
    m_transitionSets.clear();
    m_themes.clear();
    m_theme.clear();
    m_events.clear();
    m_lists.clear();
    m_tracks.clear();
    m_animations.clear();
    m_playing.clear();
    m_models.clear();
    m_bindings.clear();
    m_bindingsDirty = false;
    m_translate = nullptr;
    m_translateUser = nullptr;
    if (IFiles* fileSystem = files::get()) {
        for (const Request_t& request : m_requests) {
            for (WatchId_t watch : request.watches) {
                fileSystem->unwatch(watch);
            }
        }
    }
    m_requests.clear();
    m_loaded.clear();
    ++m_epoch;  // load jobs still running are dropped when they finish
    m_neighbors.clear();
    m_dragVisual = {};
    m_hovered = m_pressed = m_pressTarget = m_focused = m_openDropdown = m_dragScroll = m_tooltipOwner = kNone;
    m_dragCandidate = m_dragSource = m_dropTarget = m_pointerRoot = kNone;
    m_stats = {};
    m_initialized = false;
}

// ---------------------------------------------------------------------------
// Handles and bookkeeping
// ---------------------------------------------------------------------------
uint32_t CGui::resolve(WidgetId_t id) const {
    if (!id.valid() || id.index == 0 || id.index >= m_widgets.size()) {
        return kNone;
    }
    const Widget_t& w = m_widgets[id.index];
    return w.alive && w.generation == id.generation ? id.index : kNone;
}

WidgetId_t CGui::idOf(uint32_t index) const {
    if (index == kNone || index >= m_widgets.size() || !m_widgets[index].alive) {
        return {};
    }
    return WidgetId_t{.index = index, .generation = m_widgets[index].generation};
}

Root_t* CGui::rootState(uint32_t widget) {
    const uint32_t root = m_widgets[widget].root;
    for (Root_t& r : m_roots) {
        if (r.widget == root) {
            return &r;
        }
    }
    return nullptr;
}

Extra_t& CGui::extra(uint32_t widget) {
    Widget_t& w = m_widgets[widget];
    if (w.extra == kNone) {
        if (!m_freeExtras.empty()) {
            w.extra = m_freeExtras.back();
            m_freeExtras.pop_back();
        } else {
            w.extra = static_cast<uint32_t>(m_extras.size());
            m_extras.emplace_back();
        }
        m_extras[w.extra] = Extra_t{};
        m_extras[w.extra].used = true;
    }
    return m_extras[w.extra];
}

void CGui::markLayout(uint32_t widget) {
    if (Root_t* root = rootState(widget)) {
        root->layoutDirty = root->rectsDirty = root->drawDirty = true;
    }
}

void CGui::markDraw(uint32_t widget) {
    if (Root_t* root = rootState(widget)) {
        root->drawDirty = true;
    }
}

void CGui::markStyle(uint32_t widget) {
    m_widgets[widget].flags |= kFlagStyleDirty;
    if (Root_t* root = rootState(widget)) {
        root->stylesDirty = root->drawDirty = true;
    }
}

void CGui::setState(uint32_t widget, EGuiState state, bool on) {
    Widget_t& w = m_widgets[widget];
    const uint8_t bit = stateBit(state);
    const uint8_t states = on ? static_cast<uint8_t>(w.states | bit) : static_cast<uint8_t>(w.states & ~bit);
    if (states != w.states) {
        w.states = states;
        markStyle(widget);
    }
}

float CGui::scaleOf(uint32_t widget) const {
    const uint32_t root = m_widgets[widget].root;
    for (const Root_t& r : m_roots) {
        if (r.widget == root) {
            if (r.designSize.x > 0.0f && r.designSize.y > 0.0f) {
                return std::min(r.size.x / r.designSize.x, r.size.y / r.designSize.y) * m_guiScale;
            }
            return r.scale * m_guiScale;
        }
    }
    return m_guiScale;
}

float CGui::px(const Len_t& length, float scale) const {
    const float dp = length.var != 0 && length.var <= m_themeSizes.size() ? m_themeSizes[length.var - 1] : length.value;
    return dp * scale;
}

uint32_t CGui::color(const std::optional<Col_t>& c, uint32_t fallback) const {
    if (!c.has_value()) {
        return fallback;
    }
    return c->var != 0 && c->var <= m_themeColors.size() ? m_themeColors[c->var - 1] : c->rgba;
}

void CGui::pushEvent(GuiEvent_t event, uint32_t widget) {
    const Widget_t& w = m_widgets[widget];
    event.widget = idOf(widget);
    event.name = w.name;
    event.userData = w.userData;
    if (!event.target.valid()) {
        event.target = event.widget;
    }
    m_events.push_back(std::move(event));
}

bool CGui::isAncestor(uint32_t ancestor, uint32_t widget) const {
    for (uint32_t i = widget; i != kNone; i = m_widgets[i].parent) {
        if (i == ancestor) {
            return true;
        }
    }
    return false;
}

bool CGui::effectivelyVisible(uint32_t widget) const {
    for (uint32_t i = widget; i != kNone; i = m_widgets[i].parent) {
        if ((m_widgets[i].flags & kFlagVisible) == 0) {
            return false;
        }
    }
    const Root_t* r = nullptr;
    for (const Root_t& root : m_roots) {
        if (root.widget == m_widgets[widget].root) {
            r = &root;
        }
    }
    return r != nullptr && r->visible;
}

bool CGui::effectivelyEnabled(uint32_t widget) const {
    for (uint32_t i = widget; i != kNone; i = m_widgets[i].parent) {
        if ((m_widgets[i].flags & kFlagEnabled) == 0) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Roots
// ---------------------------------------------------------------------------
WidgetId_t CGui::createRoot(const GuiRootDesc_t& desc) {
    if (!m_initialized) {
        return {};
    }
    const uint32_t widget = createWidget(EWidget::kRoot, kNone);
    m_widgets[widget].name = desc.name;
    m_roots.push_back(Root_t{.widget = widget,
                             .size = desc.size,
                             .scale = desc.scale,
                             .designSize = desc.designSize,
                             .priority = desc.priority,
                             .visible = desc.visible,
                             .drawnByHost = desc.drawnByHost});
    markStyle(widget);
    markLayout(widget);
    return idOf(widget);
}

void CGui::setRootTransform(WidgetId_t root, const glm::mat3x2& transform) {
    const uint32_t i = resolve(root);
    if (i == kNone || m_widgets[i].type != EWidget::kRoot) {
        return;
    }
    Root_t* r = rootState(i);
    r->transform = glm::mat3{glm::vec3{transform[0], 0.0f}, glm::vec3{transform[1], 0.0f}, glm::vec3{transform[2], 1.0f}};
    r->transformed = r->transform != glm::mat3{1.0f};
    r->drawDirty = true;
}

void CGui::setRootSize(WidgetId_t root, glm::vec2 size) {
    const uint32_t i = resolve(root);
    if (i == kNone || m_widgets[i].type != EWidget::kRoot) {
        return;
    }
    Root_t* r = rootState(i);
    if (r->size == size) {
        return;
    }
    const float before = scaleOf(i);
    r->size = size;
    applyLayoutStyle(i);
    markLayout(i);
    if (scaleOf(i) != before) {  // design-size scaling: every pixel value changes
        for (uint32_t w = 1; w < m_widgets.size(); ++w) {
            if (m_widgets[w].alive && m_widgets[w].root == i) {
                markStyle(w);
            }
        }
    }
}

void CGui::setRootScale(WidgetId_t root, float scale, glm::vec2 designSize) {
    const uint32_t i = resolve(root);
    if (i == kNone || m_widgets[i].type != EWidget::kRoot || scale <= 0.0f) {
        return;
    }
    Root_t* r = rootState(i);
    r->scale = scale;
    r->designSize = designSize;
    for (uint32_t w = 1; w < m_widgets.size(); ++w) {
        if (m_widgets[w].alive && m_widgets[w].root == i) {
            markStyle(w);
        }
    }
    markLayout(i);
}

void CGui::setRootVisible(WidgetId_t root, bool visible) {
    const uint32_t i = resolve(root);
    if (i == kNone || m_widgets[i].type != EWidget::kRoot) {
        return;
    }
    rootState(i)->visible = visible;
}

void CGui::setRootPriority(WidgetId_t root, int priority) {
    const uint32_t i = resolve(root);
    if (i == kNone || m_widgets[i].type != EWidget::kRoot) {
        return;
    }
    rootState(i)->priority = priority;
}

float CGui::rootScale(WidgetId_t root) const {
    const uint32_t i = resolve(root);
    return i == kNone ? 0.0f : scaleOf(i);
}

// ---------------------------------------------------------------------------
// Tree
// ---------------------------------------------------------------------------
uint32_t CGui::createWidget(EWidget type, uint32_t parent) {
    uint32_t index = 0;
    if (!m_free.empty()) {
        index = m_free.back();
        m_free.pop_back();
    } else {
        index = static_cast<uint32_t>(m_widgets.size());
        m_widgets.emplace_back();
    }
    const uint32_t generation = m_widgets[index].generation;
    m_widgets[index] = Widget_t{};
    Widget_t& w = m_widgets[index];
    w.generation = generation;
    w.alive = true;
    w.type = type;
    const WidgetType_t& t = widgetType(type);
    w.flags = kFlagVisible | kFlagEnabled | kFlagHitTest | kFlagStyleDirty | (t.focusable ? kFlagFocusable : 0u);
    if (type == EWidget::kRoot) {
        w.flags &= ~kFlagHitTest;  // a root is the screen, not a widget under the pointer
        w.root = index;
    }
    if (type == EWidget::kTooltip) {
        w.flags &= ~(kFlagVisible | kFlagHitTest);  // shown by hover
    }
    if (type == EWidget::kSlider || type == EWidget::kProgressBar) {
        w.minimum = 0.0f;
        w.maximum = 1.0f;
    }
    if (type == EWidget::kDropdown || type == EWidget::kTabs) {
        w.selected = -1;
    }
    createNode(index);
    if (parent != kNone) {
        Widget_t& p = m_widgets[parent];
        w.parent = parent;
        w.root = p.root;
        w.prev = p.lastChild;
        if (p.lastChild != kNone) {
            m_widgets[p.lastChild].next = index;
        } else {
            p.firstChild = index;
        }
        p.lastChild = index;
        ++p.childCount;
        attachNode(index);
        markLayout(parent);
    }
    switch (type) {
        case EWidget::kList:
        case EWidget::kTextInput:
        case EWidget::kDropdown:
        case EWidget::kTabs:
        case EWidget::kGrid:
        case EWidget::kCustom:
            static_cast<void>(extra(index));
            break;
        default:
            break;
    }
    if (type == EWidget::kList) {
        m_lists.push_back(index);
    }
    syncMeasure(index);
    markStyle(index);
    return index;
}

WidgetId_t CGui::create(EWidget type, WidgetId_t parent) {
    const uint32_t p = resolve(parent);
    if (p == kNone || type == EWidget::kRoot) {
        return {};
    }
    return idOf(createWidget(type, p));
}

void CGui::destroyWidget(uint32_t widget) {
    // Children first (each unlinks itself from this widget).
    while (m_widgets[widget].firstChild != kNone) {
        destroyWidget(m_widgets[widget].firstChild);
    }
    Widget_t& w = m_widgets[widget];
    const uint32_t parent = w.parent;
    if ((w.flags & kFlagListRow) != 0 && parent != kNone && m_widgets[parent].extra != kNone) {
        Extra_t& list = m_extras[m_widgets[parent].extra];
        std::erase(list.rows, widget);
        std::erase(list.spareRows, widget);
    }
    if (parent != kNone) {
        detachNode(widget);
        Widget_t& p = m_widgets[parent];
        if (w.prev != kNone) {
            m_widgets[w.prev].next = w.next;
        } else {
            p.firstChild = w.next;
        }
        if (w.next != kNone) {
            m_widgets[w.next].prev = w.prev;
        } else {
            p.lastChild = w.prev;
        }
        --p.childCount;
        syncMeasure(parent);
        markLayout(parent);
    }
    if (m_focused == widget) {
        m_focused = kNone;
        if (m_platform != nullptr && w.type == EWidget::kTextInput) {
            m_platform->stopTextInput();
        }
    }
    if (m_hovered == widget) m_hovered = kNone;
    if (m_pressed == widget) m_pressed = kNone;
    if (m_pressTarget == widget) m_pressTarget = kNone;
    if (m_openDropdown == widget) m_openDropdown = kNone;
    if (m_dragScroll == widget) m_dragScroll = kNone;
    if (m_tooltipOwner == widget) m_tooltipOwner = kNone;
    if (m_dragCandidate == widget) m_dragCandidate = kNone;
    if (m_dropTarget == widget) m_dropTarget = kNone;
    if (m_dragSource == widget) {
        m_dragSource = kNone;  // the drag ends silently: its source is gone
        m_dropTarget = kNone;
    }
    if (m_pointerRoot == widget) m_pointerRoot = kNone;
    if ((w.flags & kFlagAnimated) != 0) {
        forgetAnimations(widget);
    }
    if ((w.flags & kFlagBound) != 0) {
        forgetBindings(widget);
    }
    if (!m_neighbors.empty()) {
        std::erase_if(m_neighbors, [widget](const Neighbor_t& n) { return n.widget == widget; });
    }
    destroyNode(widget);
    if (w.extra != kNone) {
        m_extras[w.extra] = Extra_t{};
        m_freeExtras.push_back(w.extra);
        w.extra = kNone;
    }
    if (w.type == EWidget::kList) {
        std::erase(m_lists, widget);
    }
    if (w.type == EWidget::kRoot) {
        std::erase_if(m_roots, [widget](const Root_t& r) { return r.widget == widget; });
    }
    w.alive = false;
    w.name.clear();
    w.text.clear();
    w.textKey.clear();
    w.generation = w.generation + 1 == 0 ? 1 : w.generation + 1;
    m_free.push_back(widget);
}

void CGui::destroy(WidgetId_t widget) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        destroyWidget(i);
    }
}

bool CGui::reparent(WidgetId_t widget, WidgetId_t parent) {
    const uint32_t i = resolve(widget);
    const uint32_t p = resolve(parent);
    if (i == kNone || p == kNone || m_widgets[i].type == EWidget::kRoot || isAncestor(i, p)) {
        return false;
    }
    // Unlink from the old parent.
    Widget_t& w = m_widgets[i];
    const uint32_t old = w.parent;
    detachNode(i);
    if (w.prev != kNone) m_widgets[w.prev].next = w.next; else m_widgets[old].firstChild = w.next;
    if (w.next != kNone) m_widgets[w.next].prev = w.prev; else m_widgets[old].lastChild = w.prev;
    --m_widgets[old].childCount;
    syncMeasure(old);
    markLayout(old);
    // Link at the end of the new one.
    Widget_t& np = m_widgets[p];
    w.parent = p;
    w.next = kNone;
    w.prev = np.lastChild;
    if (np.lastChild != kNone) m_widgets[np.lastChild].next = i; else np.firstChild = i;
    np.lastChild = i;
    ++np.childCount;
    attachNode(i);
    // The subtree may have moved to another root.
    const uint32_t root = np.root;
    m_path.clear();
    m_path.push_back(i);
    while (!m_path.empty()) {
        const uint32_t n = m_path.back();
        m_path.pop_back();
        m_widgets[n].root = root;
        markStyle(n);
        for (uint32_t c = m_widgets[n].firstChild; c != kNone; c = m_widgets[c].next) {
            m_path.push_back(c);
        }
    }
    markLayout(i);
    return true;
}

void CGui::setOrder(WidgetId_t widget, uint32_t order) {
    const uint32_t i = resolve(widget);
    if (i == kNone || m_widgets[i].parent == kNone) {
        return;
    }
    Widget_t& w = m_widgets[i];
    Widget_t& p = m_widgets[w.parent];
    detachNode(i);
    if (w.prev != kNone) m_widgets[w.prev].next = w.next; else p.firstChild = w.next;
    if (w.next != kNone) m_widgets[w.next].prev = w.prev; else p.lastChild = w.prev;
    // Find the sibling that will follow it.
    uint32_t after = p.firstChild;
    for (uint32_t n = 0; n < order && after != kNone; ++n) {
        after = m_widgets[after].next;
    }
    if (after == kNone) {
        w.prev = p.lastChild;
        w.next = kNone;
        if (p.lastChild != kNone) m_widgets[p.lastChild].next = i; else p.firstChild = i;
        p.lastChild = i;
    } else {
        w.next = after;
        w.prev = m_widgets[after].prev;
        if (w.prev != kNone) m_widgets[w.prev].next = i; else p.firstChild = i;
        m_widgets[after].prev = i;
    }
    attachNode(i);
    markLayout(i);
}

bool CGui::alive(WidgetId_t widget) const { return resolve(widget) != kNone; }

EWidget CGui::typeOf(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? EWidget::kPanel : m_widgets[i].type;
}

WidgetId_t CGui::parentOf(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? WidgetId_t{} : idOf(m_widgets[i].parent);
}

WidgetId_t CGui::rootOf(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? WidgetId_t{} : idOf(m_widgets[i].root);
}

uint32_t CGui::childCount(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? 0 : m_widgets[i].childCount;
}

WidgetId_t CGui::child(WidgetId_t widget, uint32_t index) const {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return {};
    }
    uint32_t c = m_widgets[i].firstChild;
    for (uint32_t n = 0; n < index && c != kNone; ++n) {
        c = m_widgets[c].next;
    }
    return idOf(c);
}

void CGui::setName(WidgetId_t widget, std::string_view name) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        m_widgets[i].name = name;
    }
}

std::string_view CGui::nameOf(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? std::string_view{} : std::string_view{m_widgets[i].name};
}

WidgetId_t CGui::find(std::string_view name, WidgetId_t within) const {
    // Depth-first in tree order, without a heap stack: walk the sibling links.
    auto search = [this, name](uint32_t start) -> uint32_t {
        uint32_t n = start;
        while (n != kNone) {
            if (m_widgets[n].name == name) {
                return n;
            }
            if (m_widgets[n].firstChild != kNone) {
                n = m_widgets[n].firstChild;
                continue;
            }
            while (n != kNone && n != start && m_widgets[n].next == kNone) {
                n = m_widgets[n].parent;
            }
            if (n == kNone || n == start) {
                return kNone;
            }
            n = m_widgets[n].next;
        }
        return kNone;
    };
    if (within.valid()) {
        const uint32_t i = resolve(within);
        return i == kNone ? WidgetId_t{} : idOf(search(i));
    }
    for (const Root_t& r : m_roots) {
        const uint32_t found = search(r.widget);
        if (found != kNone) {
            return idOf(found);
        }
    }
    return {};
}

void CGui::setUserData(WidgetId_t widget, uint64_t userData) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        m_widgets[i].userData = userData;
    }
}

uint64_t CGui::userData(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? 0 : m_widgets[i].userData;
}

void CGui::setVisible(WidgetId_t widget, bool visible) {
    const uint32_t i = resolve(widget);
    if (i == kNone || m_widgets[i].type == EWidget::kTooltip) {
        return;  // tooltips follow hover
    }
    Widget_t& w = m_widgets[i];
    const bool now = (w.flags & kFlagVisible) != 0;
    if (now == visible) {
        return;
    }
    w.flags = visible ? (w.flags | kFlagVisible) : (w.flags & ~kFlagVisible);
    applyLayoutStyle(i);
    markLayout(i);
    if (!visible && m_focused != kNone && isAncestor(i, m_focused)) {
        focusWidget(kNone);
    }
}

bool CGui::visible(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i != kNone && (m_widgets[i].flags & kFlagVisible) != 0;
}

void CGui::setEnabled(WidgetId_t widget, bool enabled) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return;
    }
    Widget_t& w = m_widgets[i];
    w.flags = enabled ? (w.flags | kFlagEnabled) : (w.flags & ~kFlagEnabled);
    setState(i, EGuiState::kDisabled, !enabled);
    if (!enabled && m_focused != kNone && isAncestor(i, m_focused)) {
        focusWidget(kNone);
    }
}

bool CGui::enabled(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i != kNone && (m_widgets[i].flags & kFlagEnabled) != 0;
}

void CGui::setHitTestable(WidgetId_t widget, bool hitTestable) {
    const uint32_t i = resolve(widget);
    if (i != kNone && m_widgets[i].type != EWidget::kRoot) {
        Widget_t& w = m_widgets[i];
        w.flags = hitTestable ? (w.flags | kFlagHitTest) : (w.flags & ~kFlagHitTest);
    }
}

void CGui::setFocusable(WidgetId_t widget, bool focusable) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        Widget_t& w = m_widgets[i];
        w.flags = focusable ? (w.flags | kFlagFocusable) : (w.flags & ~kFlagFocusable);
    }
}

void CGui::setNotify(WidgetId_t widget, bool notify) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        Widget_t& w = m_widgets[i];
        w.flags = notify ? (w.flags | kFlagNotify) : (w.flags & ~kFlagNotify);
    }
}

void CGui::markDirty(WidgetId_t widget) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        markDraw(i);
    }
}

// ---------------------------------------------------------------------------
// Styles
// ---------------------------------------------------------------------------
Style_t CGui::intern(const GuiStyle_t& in) {
    auto len = [this](const std::optional<GuiLength_t>& l) -> std::optional<Len_t> {
        if (!l.has_value()) {
            return std::nullopt;
        }
        Len_t out{.value = l->value, .unit = l->unit};
        if (!l->var.empty()) {
            const uint16_t index = internName(m_themeSizeNames, l->var);
            if (m_themeSizes.size() < m_themeSizeNames.size()) {
                m_themeSizes.push_back(0.0f);
            }
            out.var = static_cast<uint16_t>(index + 1);
            out.unit = EGuiUnit::kDp;
        }
        return out;
    };
    auto col = [this](const std::optional<GuiColor_t>& c) -> std::optional<Col_t> {
        if (!c.has_value()) {
            return std::nullopt;
        }
        Col_t out{.rgba = c->rgba};
        if (!c->var.empty()) {
            const uint16_t index = internName(m_themeColorNames, c->var);
            if (m_themeColors.size() < m_themeColorNames.size()) {
                m_themeColors.push_back(0);
            }
            out.var = static_cast<uint16_t>(index + 1);
        }
        return out;
    };
    auto edges = [&len](const std::optional<GuiEdges_t>& e) -> std::optional<Edges_t> {
        if (!e.has_value()) {
            return std::nullopt;
        }
        Edges_t out;
        out.edge[0] = len(e->left).value_or(Len_t{});
        out.edge[1] = len(e->top).value_or(Len_t{});
        out.edge[2] = len(e->right).value_or(Len_t{});
        out.edge[3] = len(e->bottom).value_or(Len_t{});
        return out;
    };
    Style_t s;
    s.width = len(in.width);
    s.height = len(in.height);
    s.minWidth = len(in.minWidth);
    s.minHeight = len(in.minHeight);
    s.maxWidth = len(in.maxWidth);
    s.maxHeight = len(in.maxHeight);
    s.margin = edges(in.margin);
    s.padding = edges(in.padding);
    s.flexDirection = in.flexDirection;
    s.flexWrap = in.flexWrap;
    s.flexGrow = in.flexGrow;
    s.flexShrink = in.flexShrink;
    s.flexBasis = len(in.flexBasis);
    s.gap = len(in.gap);
    s.justify = in.justify;
    s.alignItems = in.alignItems;
    s.alignSelf = in.alignSelf;
    s.alignContent = in.alignContent;
    s.position = in.position;
    s.inset = edges(in.inset);
    s.clip = in.clip;
    s.background = col(in.background);
    s.borderWidth = len(in.borderWidth);
    s.borderColor = col(in.borderColor);
    s.cornerRadius = len(in.cornerRadius);
    s.image = in.image;
    s.imageTint = col(in.imageTint);
    s.opacity = in.opacity;
    if (in.fontFamily.has_value()) {
        s.font = in.fontFamily->empty() ? uint16_t{0} : internName(m_fontNames, *in.fontFamily);
        m_fontFamilies.resize(m_fontNames.size(), kNoFamily);
    }
    s.fontSize = len(in.fontSize);
    s.textColor = col(in.textColor);
    s.textAlign = in.textAlign;
    s.textWrap = in.textWrap;
    s.lineHeight = in.lineHeight;
    s.ellipsis = in.ellipsis;
    s.transform = in.transform;
    if (!in.transitions.empty()) {
        m_transitionSets.emplace_back(in.transitions.begin(), in.transitions.end());
        s.transitions = static_cast<uint32_t>(m_transitionSets.size());
    }
    return s;
}

GuiStyle_t CGui::publish(const Style_t& s) const {
    auto len = [](const std::optional<Len_t>& l) -> std::optional<GuiLength_t> {
        if (!l.has_value()) {
            return std::nullopt;
        }
        return GuiLength_t{.value = l->value, .unit = l->unit};
    };
    auto col = [](const std::optional<Col_t>& c) -> std::optional<GuiColor_t> {
        if (!c.has_value()) {
            return std::nullopt;
        }
        return GuiColor_t{.rgba = c->rgba};
    };
    auto edges = [](const std::optional<Edges_t>& e) -> std::optional<GuiEdges_t> {
        if (!e.has_value()) {
            return std::nullopt;
        }
        auto one = [](const Len_t& l) { return GuiLength_t{.value = l.value, .unit = l.unit}; };
        return GuiEdges_t{one(e->edge[0]), one(e->edge[1]), one(e->edge[2]), one(e->edge[3])};
    };
    GuiStyle_t o;
    o.width = len(s.width);
    o.height = len(s.height);
    o.minWidth = len(s.minWidth);
    o.minHeight = len(s.minHeight);
    o.maxWidth = len(s.maxWidth);
    o.maxHeight = len(s.maxHeight);
    o.margin = edges(s.margin);
    o.padding = edges(s.padding);
    o.flexDirection = s.flexDirection;
    o.flexWrap = s.flexWrap;
    o.flexGrow = s.flexGrow;
    o.flexShrink = s.flexShrink;
    o.flexBasis = len(s.flexBasis);
    o.gap = len(s.gap);
    o.justify = s.justify;
    o.alignItems = s.alignItems;
    o.alignSelf = s.alignSelf;
    o.alignContent = s.alignContent;
    o.position = s.position;
    o.inset = edges(s.inset);
    o.clip = s.clip;
    o.background = col(s.background);
    o.borderWidth = len(s.borderWidth);
    o.borderColor = col(s.borderColor);
    o.cornerRadius = len(s.cornerRadius);
    o.image = s.image;
    o.imageTint = col(s.imageTint);
    o.opacity = s.opacity;
    if (s.font.has_value() && *s.font < m_fontNames.size()) {
        o.fontFamily = std::string_view{m_fontNames[*s.font]};
    }
    o.fontSize = len(s.fontSize);
    o.textColor = col(s.textColor);
    o.textAlign = s.textAlign;
    o.textWrap = s.textWrap;
    o.lineHeight = s.lineHeight;
    o.ellipsis = s.ellipsis;
    o.transform = s.transform;
    if (s.transitions != 0 && s.transitions <= m_transitionSets.size()) {
        o.transitions = m_transitionSets[s.transitions - 1];
    }
    return o;
}

void CGui::registerFamily(std::string_view name, FamilyId_t family) {
    if (!m_initialized || name.empty()) {
        return;
    }
    const uint16_t index = internName(m_fontNames, name);
    m_fontFamilies.resize(m_fontNames.size(), kNoFamily);
    m_fontFamilies[index] = family;
    markAllStyles();
}

void CGui::setStyle(WidgetId_t widget, const GuiStyle_t& style, EGuiState state) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return;
    }
    const Style_t interned = intern(style);
    uint32_t& slot = m_widgets[i].ownStyle[static_cast<std::size_t>(state)];
    if (slot == 0) {
        m_styles.push_back(interned);
        slot = static_cast<uint32_t>(m_styles.size());
    } else {
        mergeStyle(m_styles[slot - 1], interned);
    }
    markStyle(i);
}

void CGui::clearStyle(WidgetId_t widget) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return;
    }
    // The style blocks stay in m_styles (cleared, reused if this widget sets a style again).
    for (uint32_t slot : m_widgets[i].ownStyle) {
        if (slot != 0) {
            m_styles[slot - 1] = Style_t{};
        }
    }
    markStyle(i);
}

void CGui::defineClass(std::string_view name, const GuiStyle_t& style, EGuiState state) {
    if (!m_initialized || name.empty()) {
        return;
    }
    std::size_t index = 0;
    while (index < m_classes.size() && m_classes[index].name != name) {
        ++index;
    }
    if (index == m_classes.size()) {
        m_classes.push_back(Class_t{.name = std::string{name}});
    }
    const Style_t interned = intern(style);
    uint32_t& slot = m_classes[index].style[static_cast<std::size_t>(state)];
    if (slot == 0) {
        m_styles.push_back(interned);
        slot = static_cast<uint32_t>(m_styles.size());
    } else {
        mergeStyle(m_styles[slot - 1], interned);
    }
    for (uint32_t w = 1; w < m_widgets.size(); ++w) {
        const Widget_t& widget = m_widgets[w];
        if (widget.alive && std::find(widget.classes.begin(), widget.classes.begin() + widget.classCount, index) !=
                                widget.classes.begin() + widget.classCount) {
            markStyle(w);
        }
    }
}

void CGui::resetClass(std::string_view name) {
    for (std::size_t c = 0; c < m_classes.size(); ++c) {
        if (m_classes[c].name != name) {
            continue;
        }
        for (uint32_t slot : m_classes[c].style) {
            if (slot != 0) {
                m_styles[slot - 1] = Style_t{};
            }
        }
        for (uint32_t w = 1; w < m_widgets.size(); ++w) {
            const Widget_t& widget = m_widgets[w];
            if (widget.alive && std::find(widget.classes.begin(), widget.classes.begin() + widget.classCount, c) !=
                                    widget.classes.begin() + widget.classCount) {
                markStyle(w);
            }
        }
    }
}

bool CGui::classExists(std::string_view name) const {
    return std::ranges::find(m_classes, name, &Class_t::name) != m_classes.end();
}

bool CGui::addClass(WidgetId_t widget, std::string_view name) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return false;
    }
    for (std::size_t c = 0; c < m_classes.size(); ++c) {
        if (m_classes[c].name == name) {
            Widget_t& w = m_widgets[i];
            if (std::find(w.classes.begin(), w.classes.begin() + w.classCount, c) != w.classes.begin() + w.classCount) {
                return true;
            }
            if (w.classCount == kMaxClasses) {
                return false;
            }
            w.classes[w.classCount++] = static_cast<uint16_t>(c);
            markStyle(i);
            return true;
        }
    }
    return false;
}

void CGui::removeClass(WidgetId_t widget, std::string_view name) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return;
    }
    Widget_t& w = m_widgets[i];
    for (uint8_t n = 0; n < w.classCount; ++n) {
        if (m_classes[w.classes[n]].name == name) {
            std::copy(w.classes.begin() + n + 1, w.classes.begin() + w.classCount, w.classes.begin() + n);
            --w.classCount;
            markStyle(i);
            return;
        }
    }
}

bool CGui::hasClass(WidgetId_t widget, std::string_view name) const {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return false;
    }
    const Widget_t& w = m_widgets[i];
    for (uint8_t n = 0; n < w.classCount; ++n) {
        if (m_classes[w.classes[n]].name == name) {
            return true;
        }
    }
    return false;
}

void CGui::markAllStyles() {
    for (uint32_t w = 1; w < m_widgets.size(); ++w) {
        if (m_widgets[w].alive) {
            markStyle(w);
        }
    }
}

void CGui::setThemeColor(std::string_view name, uint32_t rgba) {
    const uint16_t index = internName(m_themeColorNames, name);
    m_themeColors.resize(m_themeColorNames.size(), 0);
    m_themeColors[index] = rgba;
    markAllStyles();
}

void CGui::setThemeSize(std::string_view name, float dp) {
    const uint16_t index = internName(m_themeSizeNames, name);
    m_themeSizes.resize(m_themeSizeNames.size(), 0.0f);
    m_themeSizes[index] = dp;
    markAllStyles();
}

// ---------------------------------------------------------------------------
// Themes: named sets of theme values; setTheme copies one into the values in use.
// ---------------------------------------------------------------------------
namespace {
Theme_t& themeNamed(std::vector<Theme_t>& themes, std::string_view name) {
    for (Theme_t& t : themes) {
        if (t.name == name) {
            return t;
        }
    }
    themes.push_back(Theme_t{.name = std::string{name}});
    return themes.back();
}

template <typename Value>
void put(std::vector<std::pair<std::string, Value>>& values, std::string_view name, Value value) {
    for (auto& [key, v] : values) {
        if (key == name) {
            v = value;
            return;
        }
    }
    values.emplace_back(std::string{name}, value);
}
}  // namespace

void CGui::defineThemeColor(std::string_view theme, std::string_view name, uint32_t rgba) {
    if (theme.empty() || name.empty()) {
        return;
    }
    put(themeNamed(m_themes, theme).colors, name, rgba);
    if (m_theme == theme) {
        setThemeColor(name, rgba);
    }
}

void CGui::defineThemeSize(std::string_view theme, std::string_view name, float dp) {
    if (theme.empty() || name.empty()) {
        return;
    }
    put(themeNamed(m_themes, theme).sizes, name, dp);
    if (m_theme == theme) {
        setThemeSize(name, dp);
    }
}

bool CGui::setTheme(std::string_view theme) {
    const auto found = std::ranges::find(m_themes, theme, &Theme_t::name);
    if (found == m_themes.end()) {
        return false;
    }
    for (const auto& [name, rgba] : found->colors) {
        const uint16_t index = internName(m_themeColorNames, name);
        m_themeColors.resize(m_themeColorNames.size(), 0);
        m_themeColors[index] = rgba;
    }
    for (const auto& [name, dp] : found->sizes) {
        const uint16_t index = internName(m_themeSizeNames, name);
        m_themeSizes.resize(m_themeSizeNames.size(), 0.0f);
        m_themeSizes[index] = dp;
    }
    m_theme = found->name;
    markAllStyles();
    return true;
}

GuiStyle_t CGui::resolvedStyle(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? GuiStyle_t{} : publish(m_widgets[i].resolved);
}

bool CGui::inState(WidgetId_t widget, EGuiState state) const {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return false;
    }
    return state == EGuiState::kNormal || (m_widgets[i].states & stateBit(state)) != 0;
}

void CGui::resolveVars(Style_t& s) const {
    auto len = [this](std::optional<Len_t>& l) {
        if (l.has_value() && l->var != 0) {
            l = Len_t{.value = m_themeSizes[l->var - 1], .unit = EGuiUnit::kDp};
        }
    };
    auto col = [this](std::optional<Col_t>& c) {
        if (c.has_value() && c->var != 0) {
            c = Col_t{.rgba = m_themeColors[c->var - 1]};
        }
    };
    auto edges = [this](std::optional<Edges_t>& e) {
        if (e.has_value()) {
            for (Len_t& l : e->edge) {
                if (l.var != 0) {
                    l = Len_t{.value = m_themeSizes[l.var - 1], .unit = EGuiUnit::kDp};
                }
            }
        }
    };
    len(s.width), len(s.height), len(s.minWidth), len(s.minHeight), len(s.maxWidth), len(s.maxHeight);
    len(s.flexBasis), len(s.gap), len(s.borderWidth), len(s.cornerRadius), len(s.fontSize);
    edges(s.margin), edges(s.padding), edges(s.inset);
    col(s.background), col(s.borderColor), col(s.imageTint), col(s.textColor);
}

// ---------------------------------------------------------------------------
// Type names (screen files, describe)
// ---------------------------------------------------------------------------
namespace {
constexpr std::array<std::string_view, 19> kTypeNames{
    "root", "panel", "label", "image", "button", "toggle", "checkbox", "radio", "slider", "progress",
    "scroll", "list", "grid", "tabs", "dropdown", "modal", "tooltip", "input", "custom"};
}  // namespace

std::string_view typeName(EWidget type) {
    const auto i = static_cast<std::size_t>(type);
    return i < kTypeNames.size() ? kTypeNames[i] : std::string_view{"?"};
}

std::optional<EWidget> typeFromName(std::string_view name) {
    for (std::size_t i = 1; i < kTypeNames.size(); ++i) {  // never "root": roots come from createRoot
        if (kTypeNames[i] == name) {
            return static_cast<EWidget>(i);
        }
    }
    return std::nullopt;
}

// Resolution order per state level (normal, hover, focused, checked, pressed, disabled): the type's defaults, then
// each class in the order added, then the widget's own style. Theme variables become plain values; unset text
// fields come from the parent.
void CGui::resolveStyles(Root_t& root) {
    root.stylesDirty = false;
    // Depth-first over the sibling links: a parent is resolved before its children.
    uint32_t n = root.widget;
    while (n != kNone) {
        Widget_t& w = m_widgets[n];
        if ((w.flags & kFlagStyleDirty) != 0) {
            w.flags &= ~kFlagStyleDirty;
            ++m_stats.stylesResolved;
            Style_t s;
            const WidgetType_t& type = widgetType(w.type);
            if (type.defaults != nullptr) {
                type.defaults(s, w.states);
            }
            for (EGuiState state : kStateOrder) {
                if (state != EGuiState::kNormal && (w.states & stateBit(state)) == 0) {
                    continue;
                }
                const auto level = static_cast<std::size_t>(state);
                for (uint8_t c = 0; c < w.classCount; ++c) {
                    const uint32_t slot = m_classes[w.classes[c]].style[level];
                    if (slot != 0) {
                        mergeStyle(s, m_styles[slot - 1]);
                    }
                }
                if (w.ownStyle[level] != 0) {
                    mergeStyle(s, m_styles[w.ownStyle[level] - 1]);
                }
            }
            resolveVars(s);
            // Inheritance of text fields (a root falls back to the module's defaults).
            const Style_t* parent = w.parent != kNone ? &m_widgets[w.parent].resolved : nullptr;
            auto inherit = [](auto& field, const auto* from, auto fallback) {
                if (!field.has_value()) {
                    field = from != nullptr && from->has_value() ? **from : fallback;
                }
            };
            inherit(s.font, parent ? &parent->font : nullptr, uint16_t{0});
            inherit(s.fontSize, parent ? &parent->fontSize : nullptr, Len_t{.value = 16.0f, .unit = EGuiUnit::kDp});
            inherit(s.textColor, parent ? &parent->textColor : nullptr, Col_t{.rgba = packColor(235, 235, 240)});
            inherit(s.textAlign, parent ? &parent->textAlign : nullptr, EGuiTextAlign::kStart);
            inherit(s.textWrap, parent ? &parent->textWrap : nullptr, false);
            inherit(s.lineHeight, parent ? &parent->lineHeight : nullptr, 1.2f);
            inherit(s.ellipsis, parent ? &parent->ellipsis : nullptr, false);
            // Transitions and keyframe animations on top (only for widgets that have them).
            if ((w.flags & kFlagAnimated) != 0 || s.transitions != 0) {
                applyAnimations(n, w.resolved, s);
            }
            m_widgets[n].flags |= kFlagResolved;

            const bool textChanged = !sameText(s, w.resolved);
            w.resolved = s;
            if (textChanged) {
                for (uint32_t c = w.firstChild; c != kNone; c = m_widgets[c].next) {
                    m_widgets[c].flags |= kFlagStyleDirty;
                }
            }
            applyLayoutStyle(n);
            if (textChanged && m_widgets[n].measured) {
                syncMeasure(n);  // re-measures
            }
            root.drawDirty = true;
        }
        // Next in depth-first order.
        if (m_widgets[n].firstChild != kNone) {
            n = m_widgets[n].firstChild;
            continue;
        }
        while (n != kNone && n != root.widget && m_widgets[n].next == kNone) {
            n = m_widgets[n].parent;
        }
        n = (n == kNone || n == root.widget) ? kNone : m_widgets[n].next;
    }
}

ZIGZAG_EXPOSE_INTERFACE(CGui, IGui, kGuiInterface)

}  // namespace zigzag::gui

ZIGZAG_EXPORT_MODULE()
