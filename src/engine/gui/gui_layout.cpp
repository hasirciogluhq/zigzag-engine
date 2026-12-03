#include "engine/gui/gui.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

#include <yoga/Yoga.h>

// gui.dll: layout through Yoga (flexbox). Yoga works in target pixels: dp values are scaled when they are handed to
// it. Yoga keeps its own dirty flags, so only changed subtrees are laid out again.
namespace zigzag::gui {
namespace {

CGui* s_measuring = nullptr;  // the module's one CGui, set around YGNodeCalculateLayout for the measure callback

YGConfigRef config() {
    static const std::unique_ptr<YGConfig, void (*)(YGConfigRef)> instance{[] {
        YGConfigRef c = YGConfigNew();
        YGConfigSetPointScaleFactor(c, 1.0f);  // round to whole target pixels
        return c;
    }(), &YGConfigFree};
    return instance.get();
}

[[nodiscard]] uint32_t indexOf(YGNodeConstRef node) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(YGNodeGetContext(node)));
}

YGSize measure(YGNodeConstRef node, float width, YGMeasureMode widthMode, float height, YGMeasureMode heightMode) {
    const float maxWidth = widthMode == YGMeasureModeUndefined || std::isnan(width) ? 0.0f : width;
    glm::vec2 size = s_measuring->measureText(indexOf(node), maxWidth, widthMode == YGMeasureModeExactly);
    if (widthMode == YGMeasureModeExactly) {
        size.x = width;
    } else if (widthMode == YGMeasureModeAtMost) {
        size.x = std::min(size.x, width);
    }
    if (heightMode == YGMeasureModeExactly) {
        size.y = height;
    } else if (heightMode == YGMeasureModeAtMost) {
        size.y = std::min(size.y, height);
    }
    return YGSize{.width = std::ceil(size.x), .height = std::ceil(size.y)};
}

struct LengthSetters_t {
    void (*points)(YGNodeRef, float) = nullptr;
    void (*percent)(YGNodeRef, float) = nullptr;
    void (*automatic)(YGNodeRef) = nullptr;  // null: unset means undefined
};

void setLength(const CGui& gui, YGNodeRef node, const std::optional<Len_t>& length, float scale, const LengthSetters_t& set) {
    if (!length.has_value() || length->unit == EGuiUnit::kUndefined || length->unit == EGuiUnit::kAuto) {
        if (set.automatic != nullptr) {
            set.automatic(node);
        } else {
            set.points(node, YGUndefined);
        }
    } else if (length->unit == EGuiUnit::kPercent) {
        set.percent(node, length->value);
    } else {
        set.points(node, gui.px(*length, scale));
    }
}

constexpr std::array<YGEdge, 4> kEdges{YGEdgeLeft, YGEdgeTop, YGEdgeRight, YGEdgeBottom};

void setMargin(const CGui& gui, YGNodeRef node, const std::optional<Edges_t>& edges, float scale) {
    for (std::size_t e = 0; e < 4; ++e) {
        const Len_t l = edges.has_value() ? edges->edge[e] : Len_t{};
        switch (l.unit) {
            case EGuiUnit::kUndefined: YGNodeStyleSetMargin(node, kEdges[e], YGUndefined); break;
            case EGuiUnit::kAuto: YGNodeStyleSetMarginAuto(node, kEdges[e]); break;
            case EGuiUnit::kPercent: YGNodeStyleSetMarginPercent(node, kEdges[e], l.value); break;
            case EGuiUnit::kDp: YGNodeStyleSetMargin(node, kEdges[e], gui.px(l, scale)); break;
        }
    }
}

void setPadding(const CGui& gui, YGNodeRef node, const std::optional<Edges_t>& edges, float scale, float extraTop) {
    for (std::size_t e = 0; e < 4; ++e) {
        const Len_t l = edges.has_value() ? edges->edge[e] : Len_t{};
        const float extra = e == 1 ? extraTop : 0.0f;
        if (l.unit == EGuiUnit::kPercent && extra == 0.0f) {
            YGNodeStyleSetPaddingPercent(node, kEdges[e], l.value);
        } else if (l.unit == EGuiUnit::kDp) {
            YGNodeStyleSetPadding(node, kEdges[e], gui.px(l, scale) + extra);
        } else {
            YGNodeStyleSetPadding(node, kEdges[e], extra);
        }
    }
}

void setInset(const CGui& gui, YGNodeRef node, const std::optional<Edges_t>& edges, float scale) {
    for (std::size_t e = 0; e < 4; ++e) {
        const Len_t l = edges.has_value() ? edges->edge[e] : Len_t{};
        if (l.unit == EGuiUnit::kPercent) {
            YGNodeStyleSetPositionPercent(node, kEdges[e], l.value);
        } else if (l.unit == EGuiUnit::kDp) {
            YGNodeStyleSetPosition(node, kEdges[e], gui.px(l, scale));
        } else {
            YGNodeStyleSetPosition(node, kEdges[e], YGUndefined);
        }
    }
}

[[nodiscard]] YGFlexDirection toYoga(EGuiFlexDirection d) {
    switch (d) {
        case EGuiFlexDirection::kRow: return YGFlexDirectionRow;
        case EGuiFlexDirection::kColumnReverse: return YGFlexDirectionColumnReverse;
        case EGuiFlexDirection::kRowReverse: return YGFlexDirectionRowReverse;
        case EGuiFlexDirection::kColumn: break;
    }
    return YGFlexDirectionColumn;
}

[[nodiscard]] YGWrap toYoga(EGuiWrap w) {
    switch (w) {
        case EGuiWrap::kWrap: return YGWrapWrap;
        case EGuiWrap::kWrapReverse: return YGWrapWrapReverse;
        case EGuiWrap::kNoWrap: break;
    }
    return YGWrapNoWrap;
}

[[nodiscard]] YGJustify toYoga(EGuiJustify j) {
    switch (j) {
        case EGuiJustify::kCenter: return YGJustifyCenter;
        case EGuiJustify::kEnd: return YGJustifyFlexEnd;
        case EGuiJustify::kSpaceBetween: return YGJustifySpaceBetween;
        case EGuiJustify::kSpaceAround: return YGJustifySpaceAround;
        case EGuiJustify::kSpaceEvenly: return YGJustifySpaceEvenly;
        case EGuiJustify::kStart: break;
    }
    return YGJustifyFlexStart;
}

[[nodiscard]] YGAlign toYoga(EGuiAlign a) {
    switch (a) {
        case EGuiAlign::kStart: return YGAlignFlexStart;
        case EGuiAlign::kCenter: return YGAlignCenter;
        case EGuiAlign::kEnd: return YGAlignFlexEnd;
        case EGuiAlign::kStretch: return YGAlignStretch;
        case EGuiAlign::kBaseline: return YGAlignBaseline;
        case EGuiAlign::kSpaceBetween: return YGAlignSpaceBetween;
        case EGuiAlign::kSpaceAround: return YGAlignSpaceAround;
        case EGuiAlign::kAuto: break;
    }
    return YGAlignAuto;
}

}  // namespace

void CGui::createNode(uint32_t widget) {
    YGNodeRef node = YGNodeNewWithConfig(config());
    YGNodeSetContext(node, reinterpret_cast<void*>(static_cast<uintptr_t>(widget)));
    m_widgets[widget].node = node;
    m_widgets[widget].measured = false;
}

void CGui::destroyNode(uint32_t widget) {
    Widget_t& w = m_widgets[widget];
    if (w.node != nullptr) {
        YGNodeFree(w.node);  // its children were removed first (destroyWidget goes bottom-up)
        w.node = nullptr;
    }
}

void CGui::attachNode(uint32_t widget) {
    const Widget_t& w = m_widgets[widget];
    syncMeasure(w.parent);  // a node with a measure function may not have children
    std::size_t index = 0;
    for (uint32_t s = w.prev; s != kNone; s = m_widgets[s].prev) {
        ++index;
    }
    YGNodeInsertChild(m_widgets[w.parent].node, w.node, index);
}

void CGui::detachNode(uint32_t widget) {
    const Widget_t& w = m_widgets[widget];
    if (w.parent != kNone) {
        YGNodeRemoveChild(m_widgets[w.parent].node, w.node);
    }
}

void CGui::syncMeasure(uint32_t widget) {
    Widget_t& w = m_widgets[widget];
    const bool wants = widgetType(w.type).hasText && w.childCount == 0;
    if (wants && !w.measured) {
        YGNodeSetMeasureFunc(w.node, &measure);
        w.measured = true;
    } else if (!wants && w.measured) {
        YGNodeSetMeasureFunc(w.node, nullptr);
        w.measured = false;
    } else if (wants) {
        YGNodeMarkDirty(w.node);  // the text or its style changed
    }
    markLayout(widget);
}

void CGui::applyLayoutStyle(uint32_t widget) {
    Widget_t& w = m_widgets[widget];
    YGNodeRef n = w.node;
    const Style_t& s = w.resolved;
    const float k = scaleOf(widget);

    YGNodeStyleSetDisplay(n, (w.flags & kFlagVisible) != 0 ? YGDisplayFlex : YGDisplayNone);
    setLength(*this, n, s.width, k, {&YGNodeStyleSetWidth, &YGNodeStyleSetWidthPercent, &YGNodeStyleSetWidthAuto});
    setLength(*this, n, s.height, k, {&YGNodeStyleSetHeight, &YGNodeStyleSetHeightPercent, &YGNodeStyleSetHeightAuto});
    setLength(*this, n, s.minWidth, k, {&YGNodeStyleSetMinWidth, &YGNodeStyleSetMinWidthPercent, nullptr});
    setLength(*this, n, s.minHeight, k, {&YGNodeStyleSetMinHeight, &YGNodeStyleSetMinHeightPercent, nullptr});
    setLength(*this, n, s.maxWidth, k, {&YGNodeStyleSetMaxWidth, &YGNodeStyleSetMaxWidthPercent, nullptr});
    setLength(*this, n, s.maxHeight, k, {&YGNodeStyleSetMaxHeight, &YGNodeStyleSetMaxHeightPercent, nullptr});
    setLength(*this, n, s.flexBasis, k, {&YGNodeStyleSetFlexBasis, &YGNodeStyleSetFlexBasisPercent, &YGNodeStyleSetFlexBasisAuto});
    setMargin(*this, n, s.margin, k);
    const float tabHeader = w.type == EWidget::kTabs ? tabHeaderHeight(widget) : 0.0f;
    setPadding(*this, n, s.padding, k, tabHeader);
    setInset(*this, n, s.inset, k);
    YGNodeStyleSetFlexDirection(n, toYoga(s.flexDirection.value_or(EGuiFlexDirection::kColumn)));
    YGNodeStyleSetFlexWrap(n, toYoga(s.flexWrap.value_or(EGuiWrap::kNoWrap)));
    YGNodeStyleSetFlexGrow(n, s.flexGrow.value_or(0.0f));
    YGNodeStyleSetFlexShrink(n, s.flexShrink.value_or(0.0f));
    YGNodeStyleSetGap(n, YGGutterAll, s.gap.has_value() && s.gap->unit == EGuiUnit::kDp ? px(*s.gap, k) : 0.0f);
    YGNodeStyleSetJustifyContent(n, toYoga(s.justify.value_or(EGuiJustify::kStart)));
    YGNodeStyleSetAlignItems(n, toYoga(s.alignItems.value_or(EGuiAlign::kStretch)));
    YGNodeStyleSetAlignSelf(n, toYoga(s.alignSelf.value_or(EGuiAlign::kAuto)));
    YGNodeStyleSetAlignContent(n, toYoga(s.alignContent.value_or(EGuiAlign::kStart)));
    YGNodeStyleSetPositionType(n, s.position.value_or(EGuiPosition::kRelative) == EGuiPosition::kAbsolute
                                      ? YGPositionTypeAbsolute
                                      : YGPositionTypeRelative);
    YGNodeStyleSetBorder(n, YGEdgeAll, s.borderWidth.has_value() ? px(*s.borderWidth, k) : 0.0f);
    const bool scrolls = w.type == EWidget::kScrollView || w.type == EWidget::kList;
    YGNodeStyleSetOverflow(n, scrolls ? YGOverflowScroll : (s.clip.value_or(false) ? YGOverflowHidden : YGOverflowVisible));

    // What the module places itself.
    if (w.type == EWidget::kRoot) {
        for (Root_t& r : m_roots) {
            if (r.widget == widget) {
                YGNodeStyleSetWidth(n, r.size.x);
                YGNodeStyleSetHeight(n, r.size.y);
            }
        }
    }
    if (w.parent != kNone && m_widgets[w.parent].type == EWidget::kGrid && !s.width.has_value()) {
        const uint32_t columns = std::max(1u, m_extras[m_widgets[w.parent].extra].columns);
        YGNodeStyleSetWidthPercent(n, 100.0f / static_cast<float>(columns));
    }
    if ((w.flags & kFlagListRow) != 0) {
        const Extra_t& list = m_extras[m_widgets[w.parent].extra];
        const float rowHeight = list.rowHeight * k;
        YGNodeStyleSetPositionType(n, YGPositionTypeAbsolute);
        YGNodeStyleSetPosition(n, YGEdgeLeft, 0.0f);
        YGNodeStyleSetPosition(n, YGEdgeRight, 0.0f);
        YGNodeStyleSetPosition(n, YGEdgeTop, static_cast<float>(w.selected) * rowHeight);
        YGNodeStyleSetPosition(n, YGEdgeBottom, YGUndefined);
        YGNodeStyleSetHeight(n, rowHeight);
    }
    if (w.type == EWidget::kTooltip) {
        YGNodeStyleSetPositionType(n, YGPositionTypeAbsolute);
        YGNodeStyleSetPosition(n, YGEdgeLeft, w.scroll.x);  // a tooltip keeps its offset from its owner in scroll
        YGNodeStyleSetPosition(n, YGEdgeTop, w.scroll.y);
        YGNodeStyleSetPosition(n, YGEdgeRight, YGUndefined);
        YGNodeStyleSetPosition(n, YGEdgeBottom, YGUndefined);
    }
}

void CGui::layoutRoot(Root_t& root) {
    YGNodeRef node = m_widgets[root.widget].node;
    if (YGNodeIsDirty(node)) {
        s_measuring = this;
        YGNodeCalculateLayout(node, root.size.x, root.size.y, YGDirectionLTR);
        s_measuring = nullptr;
        ++m_stats.dirtyLayouts;
        root.rectsDirty = true;
    }
    root.layoutDirty = false;
    if (root.rectsDirty) {
        root.rectsDirty = false;
        computeRects(root.widget, glm::vec2{0.0f});
        root.drawDirty = true;
    }
}

Draw2DRect_t CGui::layoutOf(WidgetId_t widget) const {
    const uint32_t index = resolve(widget);
    return index == kNone ? Draw2DRect_t{} : m_widgets[index].rect;
}

Draw2DRect_t CGui::contentRect(uint32_t widget) const {
    const Widget_t& w = m_widgets[widget];
    YGNodeConstRef n = w.node;
    const float left = YGNodeLayoutGetPadding(n, YGEdgeLeft) + YGNodeLayoutGetBorder(n, YGEdgeLeft);
    const float top = YGNodeLayoutGetPadding(n, YGEdgeTop) + YGNodeLayoutGetBorder(n, YGEdgeTop);
    const float right = YGNodeLayoutGetPadding(n, YGEdgeRight) + YGNodeLayoutGetBorder(n, YGEdgeRight);
    const float bottom = YGNodeLayoutGetPadding(n, YGEdgeBottom) + YGNodeLayoutGetBorder(n, YGEdgeBottom);
    return Draw2DRect_t{.x = w.rect.x + left,
                        .y = w.rect.y + top,
                        .width = std::max(0.0f, w.rect.width - left - right),
                        .height = std::max(0.0f, w.rect.height - top - bottom)};
}

void CGui::computeRects(uint32_t widget, glm::vec2 parentOrigin) {
    Widget_t& w = m_widgets[widget];
    YGNodeConstRef n = w.node;
    w.rect = Draw2DRect_t{.x = parentOrigin.x + YGNodeLayoutGetLeft(n),
                          .y = parentOrigin.y + YGNodeLayoutGetTop(n),
                          .width = YGNodeLayoutGetWidth(n),
                          .height = YGNodeLayoutGetHeight(n)};
    const glm::vec2 origin = glm::vec2{w.rect.x, w.rect.y} - w.scroll;
    glm::vec2 content{0.0f};
    for (uint32_t c = w.firstChild; c != kNone; c = m_widgets[c].next) {
        if ((m_widgets[c].flags & kFlagVisible) == 0) {
            continue;
        }
        computeRects(c, origin);
        const Draw2DRect_t& r = m_widgets[c].rect;
        content.x = std::max(content.x, r.x + r.width - origin.x + YGNodeLayoutGetMargin(m_widgets[c].node, YGEdgeRight));
        content.y = std::max(content.y, r.y + r.height - origin.y + YGNodeLayoutGetMargin(m_widgets[c].node, YGEdgeBottom));
    }
    Widget_t& self = m_widgets[widget];
    if (self.type == EWidget::kList && self.extra != kNone) {
        const Extra_t& list = m_extras[self.extra];
        content.y = static_cast<float>(list.rowCount) * list.rowHeight * scaleOf(widget) + YGNodeLayoutGetPadding(n, YGEdgeTop);
    }
    self.content = content + glm::vec2{YGNodeLayoutGetPadding(n, YGEdgeRight), YGNodeLayoutGetPadding(n, YGEdgeBottom)};
}

}  // namespace zigzag::gui
