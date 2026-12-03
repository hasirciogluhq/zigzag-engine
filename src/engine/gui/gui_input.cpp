#include "engine/gui/gui.hpp"

#include "engine/interface/i_platform.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

// gui.dll: input in (pointer, wheel, keys, text), hit testing (through root and widget transforms), pointer capture,
// capture / bubble routing, hover, focus and tab order, gamepad / keyboard navigation, drag and drop, and the event
// queue the game polls.
namespace zigzag::gui {
namespace {

constexpr float kDragThreshold = 8.0f;  // dp the pointer moves before a press becomes a scroll drag or a drag and drop
constexpr float kWheelStep = 40.0f;     // dp per wheel notch

[[nodiscard]] bool contains(const Draw2DRect_t& r, glm::vec2 p) {
    return p.x >= r.x && p.y >= r.y && p.x < r.x + r.width && p.y < r.y + r.height;
}

[[nodiscard]] bool insideClip(const Draw2DRect_t& clip, glm::vec2 p) { return clip.width <= 0.0f || contains(clip, p); }

[[nodiscard]] Draw2DRect_t intersect(const Draw2DRect_t& a, const Draw2DRect_t& b) {
    if (a.width <= 0.0f) {
        return b;
    }
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    return Draw2DRect_t{.x = x0, .y = y0, .width = std::max(std::min(a.x + a.width, b.x + b.width) - x0, 0.0001f),
                        .height = std::max(std::min(a.y + a.height, b.y + b.height) - y0, 0.0f)};
}

[[nodiscard]] bool clipsChildren(const Widget_t& w) {
    return w.resolved.clip.value_or(false) || w.type == EWidget::kScrollView || w.type == EWidget::kList ||
           w.type == EWidget::kTextInput;
}

[[nodiscard]] bool scrolls(const Widget_t& w) { return w.type == EWidget::kScrollView || w.type == EWidget::kList; }

[[nodiscard]] glm::vec2 apply(const glm::mat3& m, glm::vec2 p) {
    const glm::vec3 q = m * glm::vec3{p, 1.0f};
    return glm::vec2{q.x, q.y};
}

// Topmost hit-testable widget at p inside widget i: later children are above earlier ones. p and clip are in the
// layout space of i's parent; a transformed widget maps p into its own space (its clip then is its own box only).
// any: hit-testable or not (the inspector).
uint32_t hitNode(const CGui& gui, uint32_t i, glm::vec2 p, Draw2DRect_t clip, bool any) {
    const Widget_t& w = gui.at(i);
    if ((w.flags & kFlagVisible) == 0) {
        return kNone;
    }
    if (w.resolved.transform.has_value()) {
        if (!insideClip(clip, p)) {
            return kNone;
        }
        p = apply(glm::inverse(gui.widgetTransform(i)), p);
        clip = Draw2DRect_t{};
    }
    const Draw2DRect_t inner = clipsChildren(w) ? intersect(clip, w.rect) : clip;
    for (uint32_t c = w.lastChild; c != kNone; c = gui.at(c).prev) {
        if ((gui.at(c).flags & kFlagOverlay) != 0) {
            continue;  // tooltips never take the pointer
        }
        const uint32_t hit = hitNode(gui, c, p, inner, any);
        if (hit != kNone) {
            return hit;
        }
    }
    const bool testable = any ? w.type != EWidget::kRoot : (w.flags & kFlagHitTest) != 0;
    if (testable && contains(w.rect, p) && insideClip(clip, p)) {
        return i;
    }
    return kNone;
}

// Next widget in depth-first order inside the subtree of `scope`, kNone after the last.
uint32_t nextInTree(const CGui& gui, uint32_t n, uint32_t scope) {
    if (gui.at(n).firstChild != kNone) {
        return gui.at(n).firstChild;
    }
    while (n != kNone && n != scope && gui.at(n).next == kNone) {
        n = gui.at(n).parent;
    }
    return n == kNone || n == scope ? kNone : gui.at(n).next;
}

[[nodiscard]] bool canFocus(const CGui& gui, uint32_t n) {
    return (gui.at(n).flags & kFlagFocusable) != 0 && gui.effectivelyVisible(n) && gui.effectivelyEnabled(n);
}

[[nodiscard]] glm::vec2 centerOf(const Draw2DRect_t& r) { return {r.x + r.width * 0.5f, r.y + r.height * 0.5f}; }

void closeOpenDropdown(CGui& gui) {
    if (gui.m_openDropdown != kNone) {
        gui.m_extras[gui.at(gui.m_openDropdown).extra].open = false;
        gui.markDraw(gui.m_openDropdown);
        gui.m_openDropdown = kNone;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Hit testing
// ---------------------------------------------------------------------------
uint32_t CGui::openModal(uint32_t root) const {
    uint32_t found = kNone;
    for (uint32_t i = 1; i < m_widgets.size(); ++i) {
        const Widget_t& w = m_widgets[i];
        if (w.alive && w.type == EWidget::kModal && w.root == root && effectivelyVisible(i)) {
            if (found == kNone || isAncestor(found, i)) {
                found = i;  // a modal opened inside another one is the top one
            }
        }
    }
    return found;
}

uint32_t CGui::hitWidget(glm::vec2 point, uint32_t onlyRoot, bool any) const {
    uint32_t best = kNone;
    int bestPriority = 0;
    for (const Root_t& root : m_roots) {
        if (!root.visible || (onlyRoot != kNone && root.widget != onlyRoot) || (onlyRoot == kNone && root.drawnByHost)) {
            continue;
        }
        // Screen points go through a world-space root's transform; pointerMoveInRoot points are in root space already.
        const glm::vec2 p = onlyRoot == kNone && root.transformed ? apply(glm::inverse(root.transform), point) : point;
        uint32_t hit = kNone;
        if (m_openDropdown != kNone && m_widgets[m_openDropdown].root == root.widget &&
            contains(dropdownPopupRect(m_openDropdown), p)) {
            hit = m_openDropdown;
        } else if (const uint32_t modal = openModal(root.widget); modal != kNone) {
            hit = hitNode(*this, modal, p, Draw2DRect_t{}, any);
            if (hit == kNone) {
                hit = modal;  // the modal swallows every point of its root
            }
        } else {
            hit = hitNode(*this, root.widget, p, Draw2DRect_t{}, any);
        }
        // Later roots of equal priority are drawn above earlier ones.
        if (hit != kNone && (best == kNone || root.priority >= bestPriority)) {
            best = hit;
            bestPriority = root.priority;
        }
    }
    return best;
}

WidgetId_t CGui::hitTest(glm::vec2 position) const { return idOf(hitWidget(position)); }

WidgetId_t CGui::widgetAt(glm::vec2 position) const { return idOf(hitWidget(position, kNone, true)); }

uint32_t CGui::interactiveAncestor(uint32_t widget) const {
    for (uint32_t n = widget; n != kNone; n = m_widgets[n].parent) {
        const Widget_t& w = m_widgets[n];
        if ((w.flags & kFlagEnabled) == 0) {
            return kNone;  // a disabled widget (or ancestor) takes the press and does nothing
        }
        if (widgetType(w.type).interactive || (w.flags & kFlagNotify) != 0) {
            return effectivelyEnabled(n) ? n : kNone;
        }
    }
    return kNone;
}

// ---------------------------------------------------------------------------
// Pointer
// ---------------------------------------------------------------------------
namespace {

// kPointer* events for widgets with setNotify: capture (root -> parent), target, bubble (parent -> root).
void route(CGui& gui, EGuiEvent type, uint32_t target, glm::vec2 point) {
    if (target == kNone) {
        return;
    }
    gui.m_path.clear();
    for (uint32_t n = gui.at(target).parent; n != kNone; n = gui.at(n).parent) {
        gui.m_path.push_back(n);
    }
    const WidgetId_t targetId = gui.idOf(target);
    auto send = [&](uint32_t widget, EGuiPhase phase) {
        if ((gui.at(widget).flags & kFlagNotify) != 0) {
            gui.pushEvent(GuiEvent_t{.type = type, .phase = phase, .target = targetId, .pointer = point}, widget);
        }
    };
    for (auto it = gui.m_path.rbegin(); it != gui.m_path.rend(); ++it) {
        send(*it, EGuiPhase::kCapture);
    }
    send(target, EGuiPhase::kTarget);
    for (uint32_t n : gui.m_path) {
        send(n, EGuiPhase::kBubble);
    }
}

void setHover(CGui& gui, uint32_t hovered) {
    const uint32_t old = gui.m_hovered;
    if (old == hovered) {
        return;
    }
    for (uint32_t n = old; n != kNone; n = gui.at(n).parent) {
        if (hovered == kNone || !gui.isAncestor(n, hovered)) {
            gui.setState(n, EGuiState::kHover, false);
        }
    }
    for (uint32_t n = hovered; n != kNone; n = gui.at(n).parent) {
        gui.setState(n, EGuiState::kHover, true);
    }
    gui.m_hovered = hovered;
    if (old != kNone && (gui.at(old).flags & kFlagNotify) != 0) {
        gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kPointerLeave, .pointer = gui.m_pointer}, old);
    }
    if (hovered != kNone && (gui.at(hovered).flags & kFlagNotify) != 0) {
        gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kPointerEnter, .pointer = gui.m_pointer}, hovered);
    }
}

[[nodiscard]] uint32_t scrollAncestor(const CGui& gui, uint32_t widget) {
    for (uint32_t n = widget; n != kNone; n = gui.at(n).parent) {
        if (scrolls(gui.at(n))) {
            return n;
        }
    }
    return kNone;
}

// The vertical scroll bar of a scroll view, when its content is taller than the view (p in the view's space).
[[nodiscard]] bool onScrollBar(const CGui& gui, uint32_t view, glm::vec2 p) {
    const Widget_t& w = gui.at(view);
    const float bar = 10.0f * gui.scaleOf(view);  // a little wider than drawn: easier to grab
    return w.content.y > w.rect.height + 0.5f && p.x >= w.rect.x + w.rect.width - bar && contains(w.rect, p);
}

// The nearest drag source at or above the widget.
[[nodiscard]] uint32_t dragSourceOf(const CGui& gui, uint32_t widget) {
    for (uint32_t n = widget; n != kNone; n = gui.at(n).parent) {
        const Widget_t& w = gui.at(n);
        if (w.extra != kNone && !gui.m_extras[w.extra].dragType.empty()) {
            return gui.effectivelyEnabled(n) ? n : kNone;
        }
    }
    return kNone;
}

}  // namespace

void CGui::pointerMove(glm::vec2 position) {
    if (!m_initialized) {
        return;
    }
    m_pointer = position;
    m_pointerRoot = kNone;
    pointerMoved();
}

void CGui::pointerMoveInRoot(WidgetId_t root, glm::vec2 position) {
    const uint32_t r = resolve(root);
    if (!m_initialized || r == kNone || m_widgets[r].type != EWidget::kRoot) {
        return;
    }
    m_pointer = position;
    m_pointerRoot = r;
    pointerMoved();
}

void CGui::pointerMoved() {
    m_pointerKnown = true;
    if (m_dragSource == kNone && m_dragCandidate != kNone &&
        glm::length(pointerInRoot(m_dragCandidate) - m_dragStart) > kDragThreshold * scaleOf(m_dragCandidate)) {
        startDrag();
    }
    if (m_dragSource != kNone) {
        updateDrag();
    } else if (m_dragScroll != kNone) {
        const Widget_t& v = m_widgets[m_dragScroll];
        const glm::vec2 position = pointerInRoot(m_dragScroll);
        glm::vec2 offset = v.scroll;
        if (m_dragThumb) {
            const float range = v.content.y - v.rect.height;
            const float length = std::max(12.0f * scaleOf(m_dragScroll), v.rect.height * v.rect.height / v.content.y);
            const float track = std::max(1.0f, v.rect.height - length);
            offset.y = m_pressScroll.y + (position.y - m_pressPoint.y) * range / track;
        } else {
            offset = m_pressScroll - (position - m_pressPoint);
        }
        const glm::vec2 before = v.scroll;
        setScroll(idOf(m_dragScroll), offset);
        if (m_widgets[m_dragScroll].scroll != before) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kValueChanged, .value = m_widgets[m_dragScroll].scroll.y}, m_dragScroll);
        }
    } else if (m_pressed != kNone) {
        if (const auto drag = widgetType(m_widgets[m_pressed].type).pointerDrag) {
            drag(*this, m_pressed, pointerIn(m_pressed));
        } else if (const uint32_t view = scrollAncestor(*this, m_pressed); view != kNone && view != m_pressed &&
                   glm::length(pointerInRoot(view) - m_pressPoint) > kDragThreshold * scaleOf(view)) {
            // The press on a child becomes a drag of the scroll view: the child does not click.
            setState(m_pressed, EGuiState::kPressed, false);
            if (const auto up = widgetType(m_widgets[m_pressed].type).pointerUp) {
                up(*this, m_pressed, pointerIn(m_pressed), false);
            }
            m_pressed = kNone;
            m_dragCandidate = kNone;
            m_dragScroll = view;
            m_dragThumb = false;
            m_pressScroll = m_widgets[view].scroll;
        }
    }

    const uint32_t hit = hitWidget(m_pointer, m_pointerRoot);
    setHover(*this, hit);
    if (m_pressed != kNone) {
        setState(m_pressed, EGuiState::kPressed, hit != kNone && isAncestor(m_pressed, hit));
    }
    if (m_openDropdown != kNone) {
        const Draw2DRect_t popup = dropdownPopupRect(m_openDropdown);
        const glm::vec2 position = pointerInRoot(m_openDropdown);
        Extra_t& e = m_extras[m_widgets[m_openDropdown].extra];
        int64_t item = -1;
        if (contains(popup, position)) {
            const float line = lineHeightOf(m_openDropdown);
            item = static_cast<int64_t>((position.y - popup.y - 6.0f * scaleOf(m_openDropdown)) / line);
            item = item >= 0 && item < static_cast<int64_t>(e.items.size()) ? item : -1;
        }
        if (item != e.hoverItem) {
            e.hoverItem = item;
            markDraw(m_openDropdown);
        }
    }
}

void CGui::pointerButton(EGuiPointerButton button, bool down) {
    if (!m_initialized || button != EGuiPointerButton::kLeft) {
        return;  // only the primary button drives widgets
    }
    const glm::vec2 p = m_pointer;
    const uint32_t hit = hitWidget(m_pointer, m_pointerRoot);
    if (down) {
        if (m_openDropdown != kNone && hit != m_openDropdown) {
            closeOpenDropdown(*this);
        }
        m_tooltipTime = 0.0f;  // a press hides a tooltip until the pointer rests again
        route(*this, EGuiEvent::kPointerDown, hit, p);

        // Focus: the nearest focusable widget, or none when the press is on nothing focusable.
        uint32_t focus = kNone;
        for (uint32_t n = hit; n != kNone; n = m_widgets[n].parent) {
            if ((m_widgets[n].flags & kFlagFocusable) != 0) {
                focus = effectivelyEnabled(n) ? n : kNone;
                break;
            }
        }
        focusWidget(focus);
        resetCaret();

        const glm::vec2 rootPoint = hit != kNone ? pointerInRoot(hit) : p;
        m_dragCandidate = dragSourceOf(*this, hit);
        m_dragStart = rootPoint;
        if (const uint32_t view = scrollAncestor(*this, hit); view != kNone && onScrollBar(*this, view, pointerIn(view))) {
            m_dragCandidate = kNone;
            m_dragScroll = view;
            m_dragThumb = true;
            m_pressPoint = rootPoint;
            m_pressScroll = m_widgets[view].scroll;
            return;
        }
        const uint32_t target = interactiveAncestor(hit);
        if (target != kNone) {
            m_pressed = target;
            m_pressTarget = hit;
            m_pressPoint = rootPoint;
            setState(target, EGuiState::kPressed, true);
            if (const auto press = widgetType(m_widgets[target].type).pointerDown) {
                press(*this, target, pointerIn(target));
            }
            return;
        }
        if (const uint32_t view = scrollAncestor(*this, hit); view != kNone && m_dragCandidate == kNone) {
            m_dragScroll = view;  // a press on the content (not on a control) drags it
            m_dragThumb = false;
            m_pressPoint = rootPoint;
            m_pressScroll = m_widgets[view].scroll;
        }
        return;
    }

    route(*this, EGuiEvent::kPointerUp, hit, p);
    m_dragCandidate = kNone;
    if (m_dragSource != kNone) {
        endDrag(m_dropTarget != kNone);
        return;
    }
    m_dragScroll = kNone;
    m_dragThumb = false;
    if (m_pressed != kNone) {
        const uint32_t pressed = m_pressed;
        m_pressed = kNone;
        m_pressTarget = kNone;
        const bool inside = hit != kNone && isAncestor(pressed, hit);
        setState(pressed, EGuiState::kPressed, false);
        if (const auto release = widgetType(m_widgets[pressed].type).pointerUp) {
            release(*this, pressed, pointerIn(pressed), inside);
        }
        if (inside && alive(idOf(pressed)) &&
            (m_widgets[pressed].type == EWidget::kButton || (m_widgets[pressed].flags & kFlagNotify) != 0)) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kClick, .pointer = p}, pressed);
        }
    }
}

void CGui::wheel(glm::vec2 delta) {
    if (!m_initialized) {
        return;
    }
    for (uint32_t n = hitWidget(m_pointer, m_pointerRoot); n != kNone; n = m_widgets[n].parent) {
        const Widget_t& w = m_widgets[n];
        if (!scrolls(w)) {
            continue;
        }
        const bool canY = delta.y != 0.0f && w.content.y > w.rect.height + 0.5f;
        const bool canX = delta.x != 0.0f && w.content.x > w.rect.width + 0.5f;
        if (!canY && !canX) {
            continue;  // let an outer scroll view take it
        }
        const glm::vec2 before = w.scroll;
        scrollBy(n, -delta * kWheelStep * scaleOf(n));
        if (m_widgets[n].scroll != before) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kValueChanged, .value = m_widgets[n].scroll.y}, n);
        }
        return;
    }
}

bool CGui::wantsMouse() const {
    return (m_pointerKnown && m_hovered != kNone) || m_pressed != kNone || m_dragScroll != kNone ||
           m_openDropdown != kNone || m_dragSource != kNone;
}

bool CGui::wantsKeyboard() const { return m_focused != kNone; }

WidgetId_t CGui::hovered() const { return idOf(m_hovered); }

// ---------------------------------------------------------------------------
// Drag and drop
// ---------------------------------------------------------------------------
void CGui::setDragSource(WidgetId_t widget, std::string_view type, uint64_t payload) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return;
    }
    Extra_t& e = extra(i);
    e.dragType = type;
    e.dragPayload = payload;
}

void CGui::setDropTypes(WidgetId_t widget, std::span<const std::string_view> types) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        extra(i).dropTypes.assign(types.begin(), types.end());
    }
}

void CGui::setDragVisual(WidgetId_t visual) {
    m_dragVisual = visual;
    if (resolve(visual) != kNone && m_dragSource == kNone) {
        setVisible(visual, false);
    }
}

void CGui::startDrag() {
    m_dragSource = m_dragCandidate;
    m_dragCandidate = kNone;
    m_dropTarget = kNone;
    if (m_pressed != kNone) {  // the press turns into the drag: no click
        const uint32_t pressed = m_pressed;
        m_pressed = kNone;
        m_pressTarget = kNone;
        setState(pressed, EGuiState::kPressed, false);
        if (const auto up = widgetType(m_widgets[pressed].type).pointerUp) {
            up(*this, pressed, pointerIn(pressed), false);
        }
    }
    m_dragScroll = kNone;
    const Extra_t& e = m_extras[m_widgets[m_dragSource].extra];
    pushEvent(GuiEvent_t{.type = EGuiEvent::kDragStart, .text = e.dragType, .payload = e.dragPayload, .pointer = m_pointer},
              m_dragSource);
    if (resolve(m_dragVisual) != kNone) {
        setVisible(m_dragVisual, true);
        setHitTestable(m_dragVisual, false);
    }
}

void CGui::updateDrag() {
    const std::string type = m_extras[m_widgets[m_dragSource].extra].dragType;
    const WidgetId_t source = idOf(m_dragSource);
    uint32_t target = kNone;
    for (uint32_t n = hitWidget(m_pointer, m_pointerRoot); n != kNone; n = m_widgets[n].parent) {
        const Widget_t& w = m_widgets[n];
        if (n != m_dragSource && w.extra != kNone && std::ranges::find(m_extras[w.extra].dropTypes, type) != m_extras[w.extra].dropTypes.end()) {
            target = effectivelyEnabled(n) ? n : kNone;
            break;
        }
    }
    if (target != m_dropTarget) {
        if (m_dropTarget != kNone) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kDragLeave, .target = source, .text = type, .pointer = m_pointer}, m_dropTarget);
        }
        m_dropTarget = target;
        if (target != kNone) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kDragEnter, .target = source, .text = type, .pointer = m_pointer}, target);
        }
    }
    // The visual follows the pointer: absolute, its top-left at the pointer (in its parent's space).
    const uint32_t visual = resolve(m_dragVisual);
    if (visual != kNone && m_widgets[visual].parent != kNone) {
        const Draw2DRect_t& parent = m_widgets[m_widgets[visual].parent].rect;
        const glm::vec2 at = pointerInRoot(visual) - glm::vec2{parent.x, parent.y};
        const float k = scaleOf(visual);
        setStyle(m_dragVisual, GuiStyle_t{.position = EGuiPosition::kAbsolute,
                                          .inset = edges(dp(at.x / k), dp(at.y / k), GuiLength_t{}, GuiLength_t{})},
                 EGuiState::kNormal);
    }
}

void CGui::endDrag(bool drop) {
    const uint32_t source = m_dragSource;
    const uint32_t target = m_dropTarget;
    m_dragSource = kNone;
    m_dropTarget = kNone;
    const Extra_t& e = m_extras[m_widgets[source].extra];
    const WidgetId_t sourceId = idOf(source);
    if (drop && target != kNone) {
        pushEvent(GuiEvent_t{.type = EGuiEvent::kDrop, .target = sourceId, .text = e.dragType, .payload = e.dragPayload,
                             .pointer = m_pointer},
                  target);
    } else {
        if (target != kNone) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kDragLeave, .target = sourceId, .text = e.dragType, .pointer = m_pointer},
                      target);
        }
        pushEvent(GuiEvent_t{.type = EGuiEvent::kDragCancel, .text = e.dragType, .payload = e.dragPayload, .pointer = m_pointer},
                  source);
    }
    if (resolve(m_dragVisual) != kNone) {
        setVisible(m_dragVisual, false);
    }
}

void CGui::cancelDrag() {
    m_dragCandidate = kNone;
    if (m_dragSource != kNone) {
        endDrag(false);
    }
}

// ---------------------------------------------------------------------------
// Focus and keys
// ---------------------------------------------------------------------------
void CGui::focusWidget(uint32_t widget) {
    if (widget == m_focused) {
        return;
    }
    const uint32_t old = m_focused;
    m_focused = widget;
    if (old != kNone && m_widgets[old].alive) {
        setState(old, EGuiState::kFocused, false);
        if (m_widgets[old].type == EWidget::kTextInput) {
            Extra_t& e = m_extras[m_widgets[old].extra];
            e.composition.clear();
            if (m_platform != nullptr) {
                m_platform->stopTextInput();
            }
        }
        pushEvent(GuiEvent_t{.type = EGuiEvent::kFocusLost}, old);
    }
    if (widget != kNone) {
        setState(widget, EGuiState::kFocused, true);
        if (m_widgets[widget].type == EWidget::kTextInput && m_platform != nullptr) {
            m_platform->startTextInput();
        }
        pushEvent(GuiEvent_t{.type = EGuiEvent::kFocusGained}, widget);
    }
    m_caretTime = 0.0f;
    m_caretOn = true;
}

void CGui::setFocus(WidgetId_t widget) {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        focusWidget(kNone);
    } else if ((m_widgets[i].flags & kFlagFocusable) != 0 && effectivelyEnabled(i) && effectivelyVisible(i)) {
        focusWidget(i);
    }
}

WidgetId_t CGui::focused() const { return idOf(m_focused); }

// Tab order is tree order inside the scope: the open modal of the highest-priority root that has one, else every
// visible root from the highest priority down.
void CGui::moveFocus(bool backwards) {
    m_path.clear();
    const Root_t* modalRoot = nullptr;
    uint32_t modal = kNone;
    for (const Root_t& r : m_roots) {
        if (!r.visible) {
            continue;
        }
        const uint32_t m = openModal(r.widget);
        if (m != kNone && (modalRoot == nullptr || r.priority > modalRoot->priority)) {
            modalRoot = &r;
            modal = m;
        }
    }
    auto collect = [this](uint32_t scope) {
        for (uint32_t n = scope; n != kNone; n = nextInTree(*this, n, scope)) {
            if (canFocus(*this, n)) {
                m_path.push_back(n);
            }
        }
    };
    if (modal != kNone) {
        collect(modal);
    } else {
        // Roots by priority, highest first (few roots: a selection loop instead of a sort).
        int last = 0;
        bool first = true;
        for (std::size_t pass = 0; pass < m_roots.size(); ++pass) {
            const Root_t* pick = nullptr;
            for (const Root_t& r : m_roots) {
                if ((first || r.priority < last) && (pick == nullptr || r.priority > pick->priority)) {
                    pick = &r;
                }
            }
            if (pick == nullptr) {
                break;
            }
            last = pick->priority;
            first = false;
            for (const Root_t& r : m_roots) {
                if (r.priority == last && r.visible) {
                    collect(r.widget);
                }
            }
        }
    }
    if (m_path.empty()) {
        return;
    }
    const auto it = std::ranges::find(m_path, m_focused);
    std::size_t next = 0;
    if (it == m_path.end()) {
        next = backwards ? m_path.size() - 1 : 0;
    } else {
        const auto at = static_cast<std::size_t>(it - m_path.begin());
        next = backwards ? (at + m_path.size() - 1) % m_path.size() : (at + 1) % m_path.size();
    }
    focusWidget(m_path[next]);
}

void CGui::key(EGuiKey key, bool down, GuiModifiers_t modifiers) {
    m_modifiers = modifiers;
    if (!m_initialized || !down) {
        return;  // presses and repeats only
    }
    resetCaret();
    if (key == EGuiKey::kEscape && m_dragSource != kNone) {
        cancelDrag();
        return;
    }
    if (key == EGuiKey::kTab) {
        closeOpenDropdown(*this);
        moveFocus((modifiers & kGuiModShift) != 0);
        revealWidget(m_focused);
        return;
    }
    const uint32_t target = m_openDropdown != kNone ? m_openDropdown : m_focused;
    if (target != kNone && effectivelyEnabled(target)) {
        // An open modal takes the keys of its root: a focused widget under it gets nothing.
        const uint32_t modal = openModal(m_widgets[target].root);
        if (modal != kNone && !isAncestor(modal, target)) {
            return;
        }
        if (const auto handle = widgetType(m_widgets[target].type).key; handle != nullptr && handle(*this, target, key, modifiers)) {
            return;
        }
    }
    // Keys the focused widget does not use: arrows navigate, Escape cancels.
    switch (key) {
        case EGuiKey::kUp: navigate(EGuiNav::kUp); break;
        case EGuiKey::kDown: navigate(EGuiNav::kDown); break;
        case EGuiKey::kLeft: navigate(EGuiNav::kLeft); break;
        case EGuiKey::kRight: navigate(EGuiNav::kRight); break;
        case EGuiKey::kEscape: navigate(EGuiNav::kCancel); break;
        default: break;
    }
}

void CGui::textInput(std::string_view utf8) {
    if (!m_initialized || m_focused == kNone || m_widgets[m_focused].type != EWidget::kTextInput ||
        !effectivelyEnabled(m_focused)) {
        return;
    }
    const uint32_t modal = openModal(m_widgets[m_focused].root);
    if (modal != kNone && !isAncestor(modal, m_focused)) {
        return;
    }
    resetCaret();
    Extra_t& e = m_extras[m_widgets[m_focused].extra];
    e.composition.clear();
    insertText(m_focused, utf8);
}

void CGui::textComposition(std::string_view utf8, uint32_t cursor) {
    if (!m_initialized || m_focused == kNone || m_widgets[m_focused].type != EWidget::kTextInput) {
        return;
    }
    Extra_t& e = m_extras[m_widgets[m_focused].extra];
    e.composition = utf8;
    e.compositionCursor = std::min(cursor, static_cast<uint32_t>(utf8.size()));
    markLayout(m_focused);
}

// ---------------------------------------------------------------------------
// Navigation (gamepad / keyboard): directional focus moves inside the focus scope
// ---------------------------------------------------------------------------
void CGui::setNeighbor(WidgetId_t widget, EGuiNav direction, WidgetId_t other) {
    const uint32_t i = resolve(widget);
    if (i == kNone || direction > EGuiNav::kRight) {
        return;
    }
    std::erase_if(m_neighbors, [i, direction](const Neighbor_t& n) { return n.widget == i && n.direction == direction; });
    if (resolve(other) != kNone) {
        m_neighbors.push_back(Neighbor_t{.widget = i, .direction = direction, .other = other});
    }
}

void CGui::setNavWrap(WidgetId_t container, bool wrap) {
    const uint32_t i = resolve(container);
    if (i != kNone) {
        Widget_t& w = m_widgets[i];
        w.flags = wrap ? (w.flags | kFlagNavWrap) : (w.flags & ~kFlagNavWrap);
    }
}

// The subtree navigation looks in: the open modal of the focused widget's root, else that root; with no focus, the
// visible root of the highest priority.
uint32_t CGui::focusScope() const {
    uint32_t root = m_focused != kNone ? m_widgets[m_focused].root : kNone;
    if (root == kNone) {
        const Root_t* best = nullptr;
        for (const Root_t& r : m_roots) {
            if (r.visible && (best == nullptr || r.priority > best->priority)) {
                best = &r;
            }
        }
        root = best != nullptr ? best->widget : kNone;
    }
    if (root == kNone) {
        return kNone;
    }
    const uint32_t modal = openModal(root);
    return modal != kNone ? modal : root;
}

// The focusable widget whose centre lies that way from `from`, nearest by distance along the direction plus twice
// the sideways distance (so the same row / column wins). Nothing there: the other side of the nearest wrapping
// container.
uint32_t CGui::spatialNeighbor(uint32_t from, EGuiNav direction) const {
    const uint32_t scope = focusScope();
    if (scope == kNone) {
        return kNone;
    }
    auto search = [&](const Draw2DRect_t& fromRect, uint32_t within, bool allowSelf) {
        const glm::vec2 origin = centerOf(fromRect);
        uint32_t best = kNone;
        float bestScore = 0.0f;
        for (uint32_t n = within; n != kNone; n = nextInTree(*this, n, within)) {
            if ((n == from && !allowSelf) || !canFocus(*this, n)) {
                continue;
            }
            const glm::vec2 d = centerOf(m_widgets[n].rect) - origin;
            float along = 0.0f;
            float side = 0.0f;
            switch (direction) {
                case EGuiNav::kRight: along = d.x; side = d.y; break;
                case EGuiNav::kLeft: along = -d.x; side = d.y; break;
                case EGuiNav::kDown: along = d.y; side = d.x; break;
                default: along = -d.y; side = d.x; break;  // kUp
            }
            if (along <= 0.5f) {
                continue;
            }
            const float score = along + 2.0f * std::abs(side);
            if (best == kNone || score < bestScore) {
                best = n;
                bestScore = score;
            }
        }
        return best;
    };
    const Draw2DRect_t& f = m_widgets[from].rect;
    if (const uint32_t found = search(f, scope, false); found != kNone) {
        return found;
    }
    for (uint32_t c = m_widgets[from].parent; c != kNone && isAncestor(scope, c); c = m_widgets[c].parent) {
        if ((m_widgets[c].flags & kFlagNavWrap) == 0) {
            continue;
        }
        // Start again from just outside the container's opposite side.
        const Draw2DRect_t& box = m_widgets[c].rect;
        Draw2DRect_t outside = f;
        switch (direction) {
            case EGuiNav::kRight: outside.x = box.x - f.width; break;
            case EGuiNav::kLeft: outside.x = box.x + box.width; break;
            case EGuiNav::kDown: outside.y = box.y - f.height; break;
            default: outside.y = box.y + box.height; break;
        }
        return search(outside, c, true);
    }
    return kNone;
}

// Scroll views follow the focus: each scroll-view ancestor scrolls just enough to show the widget.
void CGui::revealWidget(uint32_t widget) {
    if (widget == kNone) {
        return;
    }
    for (uint32_t v = m_widgets[widget].parent; v != kNone; v = m_widgets[v].parent) {
        if (!scrolls(m_widgets[v])) {
            continue;
        }
        const Draw2DRect_t& r = m_widgets[widget].rect;
        const Draw2DRect_t& view = m_widgets[v].rect;
        const glm::vec2 before = m_widgets[v].scroll;
        glm::vec2 offset = before;
        if (r.y < view.y) {
            offset.y -= view.y - r.y;
        } else if (r.y + r.height > view.y + view.height) {
            offset.y += r.y + r.height - (view.y + view.height);
        }
        if (r.x < view.x) {
            offset.x -= view.x - r.x;
        } else if (r.x + r.width > view.x + view.width) {
            offset.x += r.x + r.width - (view.x + view.width);
        }
        setScroll(idOf(v), offset);
        if (m_widgets[v].scroll != before) {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kValueChanged, .value = m_widgets[v].scroll.y}, v);
        }
    }
}

void CGui::navigate(EGuiNav nav) {
    if (!m_initialized) {
        return;
    }
    resetCaret();
    const auto press = [this](uint32_t widget, EGuiKey key) {
        if (const auto handle = widgetType(m_widgets[widget].type).key) {
            return handle(*this, widget, key, 0);
        }
        return false;
    };
    switch (nav) {
        case EGuiNav::kNext:
        case EGuiNav::kPrevious:
            closeOpenDropdown(*this);
            moveFocus(nav == EGuiNav::kPrevious);
            revealWidget(m_focused);
            return;
        case EGuiNav::kActivate: {
            const uint32_t target = m_openDropdown != kNone ? m_openDropdown : m_focused;
            if (target != kNone && effectivelyEnabled(target)) {
                static_cast<void>(press(target, EGuiKey::kEnter));
            }
            return;
        }
        case EGuiNav::kCancel:
            if (m_dragSource != kNone) {
                cancelDrag();
            } else if (m_openDropdown != kNone) {
                closeOpenDropdown(*this);
            } else if (m_focused != kNone) {
                pushEvent(GuiEvent_t{.type = EGuiEvent::kCancel}, m_focused);
            } else {
                m_events.push_back(GuiEvent_t{.type = EGuiEvent::kCancel});
            }
            return;
        default:
            break;
    }
    const bool vertical = nav == EGuiNav::kUp || nav == EGuiNav::kDown;
    if (m_openDropdown != kNone) {
        if (vertical) {
            static_cast<void>(press(m_openDropdown, nav == EGuiNav::kUp ? EGuiKey::kUp : EGuiKey::kDown));
        }
        return;
    }
    if (m_focused == kNone) {
        moveFocus(false);
        revealWidget(m_focused);
        return;
    }
    // Sliders and tabs use left / right themselves.
    const EWidget type = m_widgets[m_focused].type;
    if (!vertical && (type == EWidget::kSlider || type == EWidget::kTabs)) {
        static_cast<void>(press(m_focused, nav == EGuiNav::kLeft ? EGuiKey::kLeft : EGuiKey::kRight));
        return;
    }
    for (const Neighbor_t& n : m_neighbors) {
        if (n.widget == m_focused && n.direction == nav) {
            const uint32_t other = resolve(n.other);
            if (other != kNone && canFocus(*this, other)) {
                focusWidget(other);
                revealWidget(other);
            }
            return;  // an explicit neighbour that cannot take focus blocks the move
        }
    }
    const uint32_t next = spatialNeighbor(m_focused, nav);
    if (next != kNone) {
        focusWidget(next);
        revealWidget(next);
    }
}

// ---------------------------------------------------------------------------
// Clipboard and events
// ---------------------------------------------------------------------------
void CGui::setClipboard(std::string_view text) {
    if (m_platform != nullptr) {
        m_platform->setClipboardText(std::string{text}.c_str());
    } else {
        m_clipboard = text;
    }
}

std::string CGui::clipboard() const { return m_platform != nullptr ? m_platform->clipboardText() : m_clipboard; }

std::optional<GuiEvent_t> CGui::nextEvent() {
    if (m_events.empty()) {
        return std::nullopt;
    }
    GuiEvent_t event = std::move(m_events.front());
    m_events.pop_front();
    return event;
}

}  // namespace zigzag::gui
