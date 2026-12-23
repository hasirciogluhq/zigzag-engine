#include "engine/gui/gui.hpp"

#include "engine/interface/i_vars.hpp"

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

// gui.dll: what each widget type is (one table of functions per type), the widget data setters, lists, tooltips,
// text editing and the frame update.
namespace zigzag::gui {

// ---------------------------------------------------------------------------
// UTF-8
// ---------------------------------------------------------------------------
namespace {
[[nodiscard]] bool continuation(char c) { return (static_cast<uint8_t>(c) & 0xC0u) == 0x80u; }
}  // namespace

uint32_t nextCodepoint(std::string_view text, uint32_t offset) {
    if (offset >= text.size()) {
        return static_cast<uint32_t>(text.size());
    }
    ++offset;
    while (offset < text.size() && continuation(text[offset])) {
        ++offset;
    }
    return offset;
}

uint32_t prevCodepoint(std::string_view text, uint32_t offset) {
    if (offset == 0) {
        return 0;
    }
    offset = std::min(offset, static_cast<uint32_t>(text.size()));
    --offset;
    while (offset > 0 && continuation(text[offset])) {
        --offset;
    }
    return offset;
}

uint32_t codepointCount(std::string_view text) {
    return static_cast<uint32_t>(std::ranges::count_if(text, [](char c) { return !continuation(c); }));
}

namespace {

constexpr std::string_view kBullet = "\xE2\x80\xA2";  // U+2022, shown for each character in password mode

[[nodiscard]] Len_t dpLen(float v) { return Len_t{.value = v, .unit = EGuiUnit::kDp}; }
[[nodiscard]] Edges_t dpEdges(float vertical, float horizontal) {
    return Edges_t{.edge = {dpLen(horizontal), dpLen(vertical), dpLen(horizontal), dpLen(vertical)}};
}
[[nodiscard]] Col_t rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) { return Col_t{.rgba = packColor(r, g, b, a)}; }
[[nodiscard]] bool has(uint8_t states, EGuiState s) { return (states & stateBit(s)) != 0; }
[[nodiscard]] uint8_t alphaOf(uint32_t rgba) { return static_cast<uint8_t>(rgba >> 24); }

[[nodiscard]] bool contains(const Draw2DRect_t& r, glm::vec2 p) {
    return p.x >= r.x && p.y >= r.y && p.x < r.x + r.width && p.y < r.y + r.height;
}

// ---- default looks (the first layer of every style; classes and own styles go on top) ----

void buttonLike(Style_t& s, uint8_t states) {
    s.padding = dpEdges(6.0f, 12.0f);
    s.cornerRadius = dpLen(4.0f);
    s.background = rgb(58, 63, 75);
    if (has(states, EGuiState::kHover)) s.background = rgb(72, 78, 92);
    if (has(states, EGuiState::kPressed)) s.background = rgb(40, 44, 52);
    if (has(states, EGuiState::kFocused)) {
        s.borderWidth = dpLen(1.0f);
        s.borderColor = rgb(80, 140, 240);
    }
    if (has(states, EGuiState::kDisabled)) s.opacity = 0.5f;
}

void defaultsButton(Style_t& s, uint8_t states) {
    buttonLike(s, states);
    s.textAlign = EGuiTextAlign::kCenter;
    s.justify = EGuiJustify::kCenter;
    s.alignItems = EGuiAlign::kCenter;
}

void defaultsToggle(Style_t& s, uint8_t states) {
    s.width = dpLen(44.0f);
    s.height = dpLen(24.0f);
    s.background = has(states, EGuiState::kChecked) ? rgb(60, 120, 220) : rgb(70, 72, 82);
    s.textColor = rgb(245, 245, 250);
    if (has(states, EGuiState::kDisabled)) s.opacity = 0.5f;
}

void defaultsCheck(Style_t& s, uint8_t states) {
    s.background = has(states, EGuiState::kHover) ? rgb(66, 72, 86) : rgb(50, 54, 64);
    s.alignSelf = EGuiAlign::kStart;
    if (has(states, EGuiState::kDisabled)) s.opacity = 0.5f;
}

void defaultsSlider(Style_t& s, uint8_t states) {
    s.width = dpLen(160.0f);
    s.height = dpLen(20.0f);
    s.background = rgb(60, 64, 76);
    s.textColor = has(states, EGuiState::kPressed) ? rgb(110, 165, 255) : rgb(80, 140, 240);
    if (has(states, EGuiState::kDisabled)) s.opacity = 0.5f;
}

void defaultsProgress(Style_t& s, uint8_t /*states*/) {
    s.width = dpLen(160.0f);
    s.height = dpLen(12.0f);
    s.background = rgb(60, 64, 76);
    s.textColor = rgb(80, 140, 240);
    s.cornerRadius = dpLen(6.0f);
}

void defaultsGrid(Style_t& s, uint8_t /*states*/) {
    s.flexDirection = EGuiFlexDirection::kRow;
    s.flexWrap = EGuiWrap::kWrap;
}

void defaultsTabs(Style_t& s, uint8_t /*states*/) {
    s.background = rgb(36, 39, 46);
}

void defaultsDropdown(Style_t& s, uint8_t states) {
    buttonLike(s, states);
    s.alignSelf = EGuiAlign::kStart;
}

void defaultsModal(Style_t& s, uint8_t /*states*/) {
    s.position = EGuiPosition::kAbsolute;
    s.inset = Edges_t{.edge = {dpLen(0.0f), dpLen(0.0f), dpLen(0.0f), dpLen(0.0f)}};
    s.background = rgb(0, 0, 0, 140);
    s.justify = EGuiJustify::kCenter;
    s.alignItems = EGuiAlign::kCenter;
}

void defaultsTooltip(Style_t& s, uint8_t /*states*/) {
    s.padding = dpEdges(4.0f, 8.0f);
    s.background = rgb(20, 22, 26, 235);
    s.cornerRadius = dpLen(4.0f);
    s.fontSize = dpLen(14.0f);
    s.textWrap = false;
}

void defaultsInput(Style_t& s, uint8_t states) {
    s.width = dpLen(200.0f);
    s.padding = dpEdges(6.0f, 8.0f);
    s.background = rgb(30, 32, 38);
    s.borderWidth = dpLen(1.0f);
    s.borderColor = has(states, EGuiState::kFocused) ? rgb(80, 140, 240) : rgb(90, 96, 110);
    s.cornerRadius = dpLen(3.0f);
    s.textWrap = false;
    if (has(states, EGuiState::kDisabled)) s.opacity = 0.5f;
}

// ---- drawing ----

void drawLabel(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    if (w.childCount == 0 || w.type == EWidget::kLabel || w.type == EWidget::kTooltip) {
        const std::string& text = w.text;
        gui.drawText(i, text, gui.contentRect(i), gui.color(w.resolved.textColor, 0xFFFFFFFFu), w.type != EWidget::kLabel);
    }
}

void drawToggle(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Draw2DRect_t r = w.rect;
    const float knob = r.height - 4.0f * gui.scaleOf(i);
    gui.drawRect(r, gui.color(w.resolved.background, 0), r.height * 0.5f);
    const float x = (w.flags & kFlagChecked) != 0 ? r.x + r.width - r.height + 2.0f * gui.scaleOf(i) : r.x + 2.0f * gui.scaleOf(i);
    gui.drawRect({x, r.y + (r.height - knob) * 0.5f, knob, knob}, gui.color(w.resolved.textColor, 0xFFFFFFFFu), knob * 0.5f);
}

void drawCheck(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Draw2DRect_t c = gui.contentRect(i);
    const float box = gui.lineHeightOf(i);
    const float k = gui.scaleOf(i);
    const Draw2DRect_t b{c.x, c.y + (c.height - box) * 0.5f, box, box};
    const bool radio = w.type == EWidget::kRadio;
    const uint32_t mark = gui.color(w.resolved.textColor, 0xFFFFFFFFu);
    gui.drawRect(b, gui.color(w.resolved.background, 0), radio ? box * 0.5f : 3.0f * k);
    if ((w.flags & kFlagChecked) != 0) {
        const float inset = box * 0.25f;
        const Draw2DRect_t m{b.x + inset, b.y + inset, box - 2.0f * inset, box - 2.0f * inset};
        gui.drawRect(m, mark, radio ? m.width * 0.5f : 2.0f * k);
    }
    const float gap = 6.0f * k;
    gui.drawText(i, w.text, {c.x + box + gap, c.y, std::max(0.0f, c.width - box - gap), c.height}, mark, true);
}

[[nodiscard]] float fraction(const Widget_t& w) {
    return w.maximum > w.minimum ? std::clamp((w.value - w.minimum) / (w.maximum - w.minimum), 0.0f, 1.0f) : 0.0f;
}

void drawSlider(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Draw2DRect_t r = w.rect;
    const float track = std::max(2.0f, r.height * 0.3f);
    const float x0 = r.x + r.height * 0.5f;
    const float length = std::max(0.0f, r.width - r.height);
    const float y = r.y + (r.height - track) * 0.5f;
    const uint32_t accent = gui.color(w.resolved.textColor, 0xFFFFFFFFu);
    gui.drawRect({x0, y, length, track}, gui.color(w.resolved.background, 0), track * 0.5f);
    const float at = x0 + length * fraction(w);
    gui.drawRect({x0, y, at - x0, track}, accent, track * 0.5f);
    gui.drawRect({at - r.height * 0.5f, r.y, r.height, r.height}, accent, r.height * 0.5f);
}

void drawProgress(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Draw2DRect_t r = w.rect;
    const float radius = w.resolved.cornerRadius.has_value() ? gui.px(*w.resolved.cornerRadius, gui.scaleOf(i)) : 0.0f;
    gui.drawRect(r, gui.color(w.resolved.background, 0), radius);
    gui.drawRect({r.x, r.y, r.width * fraction(w), r.height}, gui.color(w.resolved.textColor, 0xFFFFFFFFu), radius);
}

void drawTabs(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Extra_t& e = gui.m_extras[w.extra];
    if (e.items.empty()) {
        return;
    }
    const float header = gui.tabHeaderHeight(i);
    const float width = w.rect.width / static_cast<float>(e.items.size());
    const uint32_t textColor = gui.color(w.resolved.textColor, 0xFFFFFFFFu);
    const float k = gui.scaleOf(i);
    for (std::size_t t = 0; t < e.items.size(); ++t) {
        const Draw2DRect_t cell{w.rect.x + width * static_cast<float>(t), w.rect.y, width, header};
        if (static_cast<int64_t>(t) == w.selected) {
            gui.drawRect({cell.x, cell.y + cell.height - 2.0f * k, cell.width, 2.0f * k}, textColor, 0.0f);
        }
        gui.drawText(i, gui.m_extras[gui.at(i).extra].items[t], {cell.x + 6.0f * k, cell.y, cell.width - 12.0f * k, cell.height},
                     textColor, true);
    }
}

void drawDropdown(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Extra_t& e = gui.m_extras[w.extra];
    const Draw2DRect_t c = gui.contentRect(i);
    const float arrow = gui.lineHeightOf(i);
    const uint32_t textColor = gui.color(w.resolved.textColor, 0xFFFFFFFFu);
    if (w.selected >= 0 && w.selected < static_cast<int64_t>(e.items.size())) {
        gui.drawText(i, e.items[static_cast<std::size_t>(w.selected)], {c.x, c.y, std::max(0.0f, c.width - arrow), c.height},
                     textColor, true);
    }
    // A small down-pointing marker built from three shrinking bars (no glyph needed).
    const float k = gui.scaleOf(i);
    const float cx = c.x + c.width - arrow * 0.5f;
    const float cy = c.y + c.height * 0.5f - 2.0f * k;
    for (int row = 0; row < 3; ++row) {
        const float half = (3.0f - static_cast<float>(row)) * 1.5f * k;
        gui.drawRect({cx - half, cy + static_cast<float>(row) * 1.5f * k, half * 2.0f, 1.5f * k}, textColor, 0.0f);
    }
}

// What an input shows: the text (or bullets), with the IME composition at the caret. Offsets are mapped to it.
struct Shown_t {
    std::string text;
    uint32_t caret = 0;
    uint32_t anchor = 0;
};

[[nodiscard]] uint32_t toShown(const Widget_t& w, const Extra_t& e, uint32_t offset) {
    if (!e.password) {
        return offset;
    }
    return codepointCount(std::string_view{w.text}.substr(0, offset)) * static_cast<uint32_t>(kBullet.size());
}

[[nodiscard]] uint32_t fromShown(const Widget_t& w, const Extra_t& e, uint32_t shown) {
    if (!e.password) {
        return std::min(shown, static_cast<uint32_t>(w.text.size()));
    }
    const uint32_t count = shown / static_cast<uint32_t>(kBullet.size());
    uint32_t offset = 0;
    for (uint32_t n = 0; n < count && offset < w.text.size(); ++n) {
        offset = nextCodepoint(w.text, offset);
    }
    return offset;
}

[[nodiscard]] Shown_t shownText(const Widget_t& w, const Extra_t& e) {
    Shown_t s;
    if (e.password) {
        for (uint32_t n = codepointCount(w.text); n > 0; --n) {
            s.text += kBullet;
        }
    } else {
        s.text = w.text;
    }
    s.caret = toShown(w, e, e.caret);
    s.anchor = toShown(w, e, e.anchor);
    if (!e.composition.empty()) {
        s.text.insert(s.caret, e.composition);
        s.anchor = s.caret;  // no selection while composing
        s.caret += e.compositionCursor;
    }
    return s;
}

void drawInput(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Extra_t& e = gui.m_extras[w.extra];
    const Draw2DRect_t c = gui.contentRect(i);
    const uint32_t textColor = gui.color(w.resolved.textColor, 0xFFFFFFFFu);
    // Cut to the content box (the input clips its children the same way).
    const Draw2DRect_t scissor = gui.m_draw.scissor;
    const Draw2DRect_t box = gui.screenRect(c);
    if (scissor.width <= 0.0f) {
        gui.m_draw.scissor = box;
    } else {
        const float x0 = std::max(scissor.x, box.x);
        const float y0 = std::max(scissor.y, box.y);
        gui.m_draw.scissor = {x0, y0, std::max(std::min(scissor.x + scissor.width, box.x + box.width) - x0, 0.0001f),
                              std::max(std::min(scissor.y + scissor.height, box.y + box.height) - y0, 0.0f)};
    }
    if (w.text.empty() && e.composition.empty()) {
        const uint32_t faded = (textColor & 0x00FFFFFFu) | (static_cast<uint32_t>(alphaOf(textColor) / 2) << 24);
        gui.drawText(i, e.placeholder, c, faded, true);
    }
    const Shown_t shown = shownText(w, e);
    const TextLayout_t layout = gui.layoutText(i, shown.text, 0.0f);
    const glm::vec2 origin{c.x - e.textScroll, c.y + (c.height - layout.height) * 0.5f};
    if (shown.anchor != shown.caret && gui.m_focused == i) {
        const uint32_t a = std::min(shown.anchor, shown.caret);
        const uint32_t b = std::max(shown.anchor, shown.caret);
        for (const TextRect_t& r : gui.m_text->selectionRects(layout, a, b)) {
            gui.drawRect({origin.x + r.x, origin.y + r.y, r.width, r.height}, packColor(80, 140, 240, 120), 0.0f);
        }
    }
    if (!shown.text.empty()) {
        gui.drawLayout(layout, origin, textColor);
    }
    if (!e.composition.empty()) {  // underline the text being composed
        const TextCaret_t from = gui.m_text->caret(layout, toShown(w, e, e.caret));
        const TextCaret_t to = gui.m_text->caret(layout, toShown(w, e, e.caret) + static_cast<uint32_t>(e.composition.size()));
        gui.drawRect({origin.x + from.x, origin.y + from.y + from.height - 1.0f, to.x - from.x, 1.0f}, textColor, 0.0f);
    }
    if (gui.m_focused == i && gui.m_caretOn) {
        const TextCaret_t caret = gui.m_text->caret(layout, shown.caret);
        const float height = caret.height > 0.0f ? caret.height : gui.lineHeightOf(i);
        gui.drawRect({std::round(origin.x + caret.x), origin.y + caret.y, std::max(1.0f, gui.scaleOf(i)), height}, textColor, 0.0f);
    }
    gui.m_draw.scissor = scissor;
}

void drawCustom(CGui& gui, uint32_t i) {
    const Widget_t& w = gui.at(i);
    const Extra_t& e = gui.m_extras[w.extra];
    if (e.draw == nullptr) {
        return;
    }
    const Draw2DList_t list = e.draw(gui.idOf(i), w.rect, gui.m_draw.opacity, e.drawUser);
    Root_t& r = *gui.m_draw.root;
    const auto baseVertex = static_cast<uint32_t>(r.vertices.size());
    const auto baseIndex = static_cast<uint32_t>(r.indices.size());
    r.vertices.insert(r.vertices.end(), list.vertices.begin(), list.vertices.end());
    if (gui.m_draw.transformed) {
        for (std::size_t v = baseVertex; v < r.vertices.size(); ++v) {
            const glm::vec3 p = gui.m_draw.transform * glm::vec3{r.vertices[v].position, 1.0f};
            r.vertices[v].position = glm::vec2{p.x, p.y};
        }
    }
    r.indices.insert(r.indices.end(), list.indices.begin(), list.indices.end());
    for (Draw2DCommand_t command : list.commands) {
        command.firstIndex += baseIndex;
        command.baseVertex += baseVertex;
        if (command.scissor.width <= 0.0f) {
            command.scissor = gui.m_draw.scissor;
        }
        if (command.clip.width <= 0.0f) {
            command.clip = gui.m_draw.clip;
            command.clipRadius = gui.m_draw.clipRadius;
        }
        r.commands.push_back(command);
    }
}

// ---- behaviour ----

void toggleUp(CGui& gui, uint32_t i, glm::vec2 /*point*/, bool inside) {
    if (inside) {
        gui.setCheckedInternal(i, (gui.at(i).flags & kFlagChecked) == 0, true);
    }
}

void radioUp(CGui& gui, uint32_t i, glm::vec2 /*point*/, bool inside) {
    if (inside && (gui.at(i).flags & kFlagChecked) == 0) {
        gui.setCheckedInternal(i, true, true);
    }
}

bool toggleKey(CGui& gui, uint32_t i, EGuiKey key, GuiModifiers_t /*modifiers*/) {
    if (key != EGuiKey::kSpace && key != EGuiKey::kEnter) {
        return false;
    }
    if (gui.at(i).type == EWidget::kRadio) {
        gui.setCheckedInternal(i, true, true);
    } else {
        gui.setCheckedInternal(i, (gui.at(i).flags & kFlagChecked) == 0, true);
    }
    return true;
}

bool buttonKey(CGui& gui, uint32_t i, EGuiKey key, GuiModifiers_t /*modifiers*/) {
    if (key != EGuiKey::kSpace && key != EGuiKey::kEnter) {
        return false;
    }
    gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kClick}, i);
    return true;
}

void sliderAt(CGui& gui, uint32_t i, glm::vec2 point) {
    const Widget_t& w = gui.at(i);
    const float x0 = w.rect.x + w.rect.height * 0.5f;
    const float length = std::max(1.0f, w.rect.width - w.rect.height);
    const float t = std::clamp((point.x - x0) / length, 0.0f, 1.0f);
    gui.setValueInternal(i, w.minimum + t * (w.maximum - w.minimum), true);
}

bool sliderKey(CGui& gui, uint32_t i, EGuiKey key, GuiModifiers_t /*modifiers*/) {
    const Widget_t& w = gui.at(i);
    const float step = w.step > 0.0f ? w.step : (w.maximum - w.minimum) / 20.0f;
    switch (key) {
        case EGuiKey::kLeft:
        case EGuiKey::kDown: gui.setValueInternal(i, w.value - step, true); return true;
        case EGuiKey::kRight:
        case EGuiKey::kUp: gui.setValueInternal(i, w.value + step, true); return true;
        case EGuiKey::kHome: gui.setValueInternal(i, w.minimum, true); return true;
        case EGuiKey::kEnd: gui.setValueInternal(i, w.maximum, true); return true;
        default: return false;
    }
}

void tabsDown(CGui& gui, uint32_t i, glm::vec2 point) {
    const int64_t tab = gui.tabAt(i, point);
    if (tab >= 0) {
        gui.setSelectedInternal(i, tab, true);
    }
}

bool tabsKey(CGui& gui, uint32_t i, EGuiKey key, GuiModifiers_t /*modifiers*/) {
    const auto count = static_cast<int64_t>(gui.m_extras[gui.at(i).extra].items.size());
    if (count == 0) {
        return false;
    }
    const int64_t current = gui.at(i).selected;
    if (key == EGuiKey::kLeft) {
        gui.setSelectedInternal(i, (current + count - 1) % count, true);
        return true;
    }
    if (key == EGuiKey::kRight) {
        gui.setSelectedInternal(i, (current + 1) % count, true);
        return true;
    }
    return false;
}

void closeDropdown(CGui& gui, uint32_t i) {
    gui.m_extras[gui.at(i).extra].open = false;
    if (gui.m_openDropdown == i) {
        gui.m_openDropdown = kNone;
    }
    gui.markDraw(i);
}

void dropdownDown(CGui& gui, uint32_t i, glm::vec2 point) {
    Extra_t& e = gui.m_extras[gui.at(i).extra];
    if (!e.open) {
        if (gui.m_openDropdown != kNone) {
            closeDropdown(gui, gui.m_openDropdown);
        }
        e.open = true;
        e.hoverItem = gui.at(i).selected;
        gui.m_openDropdown = i;
        gui.markDraw(i);
        return;
    }
    const Draw2DRect_t popup = gui.dropdownPopupRect(i);
    if (contains(popup, point)) {
        const float line = gui.lineHeightOf(i);
        const auto item = static_cast<int64_t>((point.y - popup.y - 6.0f * gui.scaleOf(i)) / line);
        if (item >= 0 && item < static_cast<int64_t>(e.items.size())) {
            gui.setSelectedInternal(i, item, true);
        }
    }
    closeDropdown(gui, i);
}

bool dropdownKey(CGui& gui, uint32_t i, EGuiKey key, GuiModifiers_t /*modifiers*/) {
    Extra_t& e = gui.m_extras[gui.at(i).extra];
    const auto count = static_cast<int64_t>(e.items.size());
    if (!e.open) {
        if (key == EGuiKey::kEnter || key == EGuiKey::kSpace) {
            dropdownDown(gui, i, glm::vec2{-1.0e9f});
            return true;
        }
        if ((key == EGuiKey::kDown || key == EGuiKey::kUp) && count > 0) {
            const int64_t next = std::clamp(gui.at(i).selected + (key == EGuiKey::kDown ? 1 : -1), int64_t{0}, count - 1);
            gui.setSelectedInternal(i, next, true);
            return true;
        }
        return false;
    }
    switch (key) {
        case EGuiKey::kDown: e.hoverItem = std::min(e.hoverItem + 1, count - 1); gui.markDraw(i); return true;
        case EGuiKey::kUp: e.hoverItem = std::max(e.hoverItem - 1, int64_t{0}); gui.markDraw(i); return true;
        case EGuiKey::kEnter:
        case EGuiKey::kSpace:
            if (e.hoverItem >= 0 && e.hoverItem < count) {
                gui.setSelectedInternal(i, e.hoverItem, true);
            }
            closeDropdown(gui, i);
            return true;
        case EGuiKey::kEscape: closeDropdown(gui, i); return true;
        default: return false;
    }
}

void inputDown(CGui& gui, uint32_t i, glm::vec2 point) {
    Extra_t& e = gui.extra(i);
    e.caret = gui.caretFromPoint(i, point);
    if ((gui.m_modifiers & kGuiModShift) == 0) {
        e.anchor = e.caret;
    }
    gui.markDraw(i);
}

void inputDrag(CGui& gui, uint32_t i, glm::vec2 point) {
    const uint32_t caret = gui.caretFromPoint(i, point);
    Extra_t& e = gui.extra(i);
    if (caret != e.caret) {
        e.caret = caret;
        gui.keepCaretVisible(i);
        gui.markDraw(i);
    }
}

void changed(CGui& gui, uint32_t i) {
    gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kTextChanged, .text = gui.at(i).text}, i);
    gui.writeBack(i, EGuiBind::kText);
    gui.keepCaretVisible(i);
    gui.markDraw(i);
}

// Word jumps: letters, digits, '_' and every non-ASCII byte are word characters (so a jump never stops inside a
// UTF-8 sequence); the rest separates words.
[[nodiscard]] bool wordChar(char c) {
    const auto u = static_cast<uint8_t>(c);
    return u >= 0x80u || (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || c == '_';
}

[[nodiscard]] uint32_t wordLeft(std::string_view text, uint32_t at) {
    while (at > 0 && !wordChar(text[at - 1])) --at;
    while (at > 0 && wordChar(text[at - 1])) --at;
    return at;
}

[[nodiscard]] uint32_t wordRight(std::string_view text, uint32_t at) {
    const auto size = static_cast<uint32_t>(text.size());
    while (at < size && !wordChar(text[at])) ++at;
    while (at < size && wordChar(text[at])) ++at;
    return at;
}

bool inputKey(CGui& gui, uint32_t i, EGuiKey key, GuiModifiers_t modifiers) {
    const bool shift = (modifiers & kGuiModShift) != 0;
    const bool shortcut = (modifiers & kGuiModShortcut) != 0;
    const bool word = shortcut || (modifiers & kGuiModAlt) != 0;
    const std::string& text = gui.at(i).text;
    const auto size = static_cast<uint32_t>(text.size());
    // Caret stops are clusters (a letter with its combining marks) from the text module; with a word modifier whole
    // words (a password field jumps to its ends: it shows no words).
    auto stop = [&gui, i, word, size](uint32_t offset, bool forward) {
        if (word) {
            if (gui.m_extras[gui.at(i).extra].password) {
                return forward ? size : 0u;
            }
            return forward ? wordRight(gui.at(i).text, offset) : wordLeft(gui.at(i).text, offset);
        }
        const TextLayout_t layout = gui.layoutText(i, gui.at(i).text, 0.0f);
        return forward ? gui.m_text->nextCaretStop(layout, offset) : gui.m_text->previousCaretStop(layout, offset);
    };
    Extra_t& e = gui.extra(i);
    const uint32_t lo = std::min(e.anchor, e.caret);
    const uint32_t hi = std::max(e.anchor, e.caret);
    auto move = [&](uint32_t to) {
        Extra_t& x = gui.extra(i);
        x.caret = to;
        if (!shift) {
            x.anchor = to;
        }
        gui.keepCaretVisible(i);
        gui.markDraw(i);
    };
    switch (key) {
        case EGuiKey::kLeft:
            move(!shift && lo != hi ? lo : stop(e.caret, false));
            return true;
        case EGuiKey::kRight:
            move(!shift && lo != hi ? hi : stop(e.caret, true));
            return true;
        case EGuiKey::kHome: move(0); return true;
        case EGuiKey::kEnd: move(size); return true;
        case EGuiKey::kBackspace:
        case EGuiKey::kDelete: {
            if (lo == hi) {
                const uint32_t other = stop(e.caret, key == EGuiKey::kDelete);
                Extra_t& x = gui.extra(i);
                x.anchor = other;
                if (other == x.caret) {
                    return true;
                }
            }
            gui.deleteSelection(i);
            changed(gui, i);
            return true;
        }
        case EGuiKey::kEnter:
            gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kSubmit, .text = text}, i);
            return true;
        case EGuiKey::kA:
            if (shortcut) {
                Extra_t& x = gui.extra(i);
                x.anchor = 0;
                x.caret = size;
                gui.markDraw(i);
            }
            return shortcut;
        case EGuiKey::kC:
        case EGuiKey::kX:
            if (!shortcut || lo == hi || e.password) {
                return shortcut;  // a password never leaves the field
            }
            gui.setClipboard(std::string_view{text}.substr(lo, hi - lo));
            if (key == EGuiKey::kX) {
                gui.deleteSelection(i);
                changed(gui, i);
            }
            return true;
        case EGuiKey::kV:
            if (shortcut) {
                gui.insertText(i, gui.clipboard());
            }
            return shortcut;
        default:
            return false;
    }
}

// ---- the table ----

const std::array<WidgetType_t, 19> kTypes = [] {
    std::array<WidgetType_t, 19> t{};
    auto at = [&t](EWidget type) -> WidgetType_t& { return t[static_cast<std::size_t>(type)]; };
    at(EWidget::kLabel) = {.hasText = true, .draw = &drawLabel};
    at(EWidget::kButton) = {.focusable = true, .interactive = true, .hasText = true, .defaults = &defaultsButton,
                            .key = &buttonKey, .draw = &drawLabel};
    at(EWidget::kToggle) = {.focusable = true, .interactive = true, .drawsParts = true, .defaults = &defaultsToggle,
                            .pointerUp = &toggleUp, .key = &toggleKey, .draw = &drawToggle};
    at(EWidget::kCheckbox) = {.focusable = true, .interactive = true, .hasText = true, .drawsParts = true,
                              .defaults = &defaultsCheck, .pointerUp = &toggleUp, .key = &toggleKey, .draw = &drawCheck};
    at(EWidget::kRadio) = {.focusable = true, .interactive = true, .hasText = true, .drawsParts = true,
                           .defaults = &defaultsCheck, .pointerUp = &radioUp, .key = &toggleKey, .draw = &drawCheck};
    at(EWidget::kSlider) = {.focusable = true, .interactive = true, .drawsParts = true, .defaults = &defaultsSlider,
                            .pointerDown = &sliderAt, .pointerDrag = &sliderAt, .key = &sliderKey, .draw = &drawSlider};
    at(EWidget::kProgressBar) = {.drawsParts = true, .defaults = &defaultsProgress, .draw = &drawProgress};
    at(EWidget::kGrid) = {.defaults = &defaultsGrid};
    at(EWidget::kTabs) = {.focusable = true, .interactive = true, .defaults = &defaultsTabs, .pointerDown = &tabsDown,
                          .key = &tabsKey, .draw = &drawTabs};
    at(EWidget::kDropdown) = {.focusable = true, .interactive = true, .hasText = true, .defaults = &defaultsDropdown,
                              .pointerDown = &dropdownDown, .key = &dropdownKey, .draw = &drawDropdown};
    at(EWidget::kModal) = {.defaults = &defaultsModal};
    at(EWidget::kTooltip) = {.hasText = true, .defaults = &defaultsTooltip, .draw = &drawLabel};
    at(EWidget::kTextInput) = {.focusable = true, .interactive = true, .hasText = true, .defaults = &defaultsInput,
                               .pointerDown = &inputDown, .pointerDrag = &inputDrag, .key = &inputKey, .draw = &drawInput};
    at(EWidget::kCustom) = {.draw = &drawCustom};
    return t;
}();

}  // namespace

const WidgetType_t& widgetType(EWidget type) { return kTypes[static_cast<std::size_t>(type)]; }

// ---------------------------------------------------------------------------
// Measuring (Yoga's measure callback for widgets with text and no children)
// ---------------------------------------------------------------------------
glm::vec2 CGui::measureText(uint32_t widget, float maxWidth, bool /*widthExact*/) {
    const Widget_t& w = m_widgets[widget];
    const float line = lineHeightOf(widget);
    switch (w.type) {
        case EWidget::kCheckbox:
        case EWidget::kRadio: {
            const float text = w.text.empty() ? 0.0f : 6.0f * scaleOf(widget) + textWidth(widget, w.text);
            return {line + text, line};
        }
        case EWidget::kTextInput: return {0.0f, line};
        case EWidget::kDropdown: {
            float widest = 0.0f;
            for (const std::string& item : m_extras[w.extra].items) {
                widest = std::max(widest, textWidth(widget, item));
            }
            return {widest + line, line};
        }
        default: break;
    }
    if (w.text.empty()) {
        return {0.0f, w.type == EWidget::kLabel ? 0.0f : line};
    }
    const bool wrap = w.resolved.textWrap.value_or(false);
    const TextSize_t size = m_text->measure(familyOf(widget), w.text, textOptions(widget, wrap ? maxWidth : 0.0f));
    return {size.width, std::max(size.height, line)};
}

// ---------------------------------------------------------------------------
// Data setters
// ---------------------------------------------------------------------------
void CGui::setText(WidgetId_t widget, std::string_view utf8) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        setTextSource(i, utf8);
    }
}

void CGui::setTextInternal(uint32_t i, std::string_view utf8) {
    if (m_widgets[i].text == utf8) {
        return;
    }
    m_widgets[i].text = utf8;
    if (m_widgets[i].type == EWidget::kTextInput) {
        Extra_t& e = extra(i);
        e.caret = e.anchor = static_cast<uint32_t>(utf8.size());
        e.textScroll = 0.0f;
    }
    if (m_widgets[i].measured) {
        syncMeasure(i);
    }
    markDraw(i);
}

std::string_view CGui::text(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? std::string_view{} : std::string_view{m_widgets[i].text};
}

void CGui::setCheckedInternal(uint32_t widget, bool checked, bool notify) {
    Widget_t& w = m_widgets[widget];
    const bool now = (w.flags & kFlagChecked) != 0;
    if (now == checked) {
        return;
    }
    w.flags = checked ? (w.flags | kFlagChecked) : (w.flags & ~kFlagChecked);
    setState(widget, EGuiState::kChecked, checked);
    markDraw(widget);
    if (checked && w.type == EWidget::kRadio) {
        const uint32_t root = w.root;
        const uint32_t group = w.group;
        for (uint32_t o = 1; o < m_widgets.size(); ++o) {
            Widget_t& other = m_widgets[o];
            if (o != widget && other.alive && other.type == EWidget::kRadio && other.root == root && other.group == group &&
                (other.flags & kFlagChecked) != 0) {
                other.flags &= ~kFlagChecked;
                setState(o, EGuiState::kChecked, false);
                markDraw(o);
                if (notify) {
                    writeBack(o, EGuiBind::kChecked);
                }
            }
        }
    }
    if (notify) {
        pushEvent(GuiEvent_t{.type = EGuiEvent::kValueChanged, .value = checked ? 1.0f : 0.0f, .checked = checked}, widget);
        writeBack(widget, EGuiBind::kChecked);
    }
}

void CGui::setChecked(WidgetId_t widget, bool checked) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        setCheckedInternal(i, checked, false);
    }
}

bool CGui::checked(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i != kNone && (m_widgets[i].flags & kFlagChecked) != 0;
}

void CGui::setGroup(WidgetId_t radio, uint32_t group) {
    const uint32_t i = resolve(radio);
    if (i != kNone) {
        m_widgets[i].group = group;
    }
}

void CGui::setRange(WidgetId_t widget, float minimum, float maximum, float step) {
    const uint32_t i = resolve(widget);
    if (i == kNone || maximum < minimum) {
        return;
    }
    Widget_t& w = m_widgets[i];
    w.minimum = minimum;
    w.maximum = maximum;
    w.step = std::max(0.0f, step);
    setValueInternal(i, w.value, false);
    markDraw(i);
}

void CGui::setValueInternal(uint32_t widget, float value, bool notify) {
    Widget_t& w = m_widgets[widget];
    value = std::clamp(value, w.minimum, w.maximum);
    if (w.step > 0.0f) {
        value = std::min(w.maximum, w.minimum + std::round((value - w.minimum) / w.step) * w.step);
    }
    if (value == w.value) {
        return;
    }
    w.value = value;
    markDraw(widget);
    if (notify) {
        pushEvent(GuiEvent_t{.type = EGuiEvent::kValueChanged, .value = value}, widget);
        writeBack(widget, EGuiBind::kValue);
    }
}

void CGui::setValue(WidgetId_t widget, float value) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        setValueInternal(i, value, false);
    }
}

float CGui::value(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? 0.0f : m_widgets[i].value;
}

void CGui::setItems(WidgetId_t dropdown, std::span<const std::string_view> items) {
    const uint32_t i = resolve(dropdown);
    if (i == kNone || m_widgets[i].type != EWidget::kDropdown) {
        return;
    }
    Extra_t& e = extra(i);
    e.itemSources.assign(items.begin(), items.end());
    e.items.clear();
    for (const std::string& item : e.itemSources) {
        e.items.push_back(m_bindings.translated(item));
    }
    Widget_t& w = m_widgets[i];
    if (w.selected >= static_cast<int64_t>(e.items.size())) {
        w.selected = e.items.empty() ? -1 : 0;
    } else if (w.selected < 0 && !e.items.empty()) {
        w.selected = 0;
    }
    if (w.measured) {
        syncMeasure(i);
    }
    markDraw(i);
}

void CGui::setSelectedInternal(uint32_t widget, int64_t index, bool notify) {
    Widget_t& w = m_widgets[widget];
    const auto count = static_cast<int64_t>(w.extra != kNone ? m_extras[w.extra].items.size() : 0);
    if (index < 0 || index >= count || index == w.selected) {
        return;
    }
    w.selected = index;
    if (w.type == EWidget::kTabs) {
        int64_t page = 0;
        for (uint32_t c = m_widgets[widget].firstChild; c != kNone; c = m_widgets[c].next, ++page) {
            Widget_t& child = m_widgets[c];
            const bool show = page == index;
            child.flags = show ? (child.flags | kFlagVisible) : (child.flags & ~kFlagVisible);
            applyLayoutStyle(c);
            if (!show && m_focused != kNone && isAncestor(c, m_focused)) {
                focusWidget(kNone);
            }
        }
        markLayout(widget);
    }
    markDraw(widget);
    if (notify) {
        pushEvent(GuiEvent_t{.type = EGuiEvent::kValueChanged, .value = static_cast<float>(index), .index = index}, widget);
        writeBack(widget, EGuiBind::kSelected);
    }
}

void CGui::setSelected(WidgetId_t widget, int64_t index) {
    const uint32_t i = resolve(widget);
    if (i != kNone) {
        setSelectedInternal(i, index, false);
    }
}

int64_t CGui::selected(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? -1 : m_widgets[i].selected;
}

bool CGui::dropdownOpen(WidgetId_t dropdown) const {
    const uint32_t i = resolve(dropdown);
    return i != kNone && i == m_openDropdown;
}

WidgetId_t CGui::addTab(WidgetId_t tabs, std::string_view label) {
    const uint32_t i = resolve(tabs);
    if (i == kNone || m_widgets[i].type != EWidget::kTabs) {
        return {};
    }
    const uint32_t page = createWidget(EWidget::kPanel, i);
    setStyle(idOf(page), GuiStyle_t{.flexGrow = 1.0f}, EGuiState::kNormal);
    extra(i).itemSources.emplace_back(label);
    extra(i).items.push_back(m_bindings.translated(label));
    if (m_widgets[i].selected < 0) {
        m_widgets[i].selected = 0;
    } else {
        m_widgets[page].flags &= ~kFlagVisible;
        applyLayoutStyle(page);
    }
    markLayout(i);
    return idOf(page);
}

void CGui::setGridColumns(WidgetId_t grid, uint32_t columns) {
    const uint32_t i = resolve(grid);
    if (i == kNone || m_widgets[i].type != EWidget::kGrid) {
        return;
    }
    extra(i).columns = std::max(1u, columns);
    for (uint32_t c = m_widgets[i].firstChild; c != kNone; c = m_widgets[c].next) {
        markStyle(c);
    }
}

void CGui::clampScroll(uint32_t widget) {
    Widget_t& w = m_widgets[widget];
    const glm::vec2 limit{std::max(0.0f, w.content.x - w.rect.width), std::max(0.0f, w.content.y - w.rect.height)};
    const glm::vec2 clamped = glm::clamp(w.scroll, glm::vec2{0.0f}, limit);
    if (clamped != w.scroll) {
        w.scroll = clamped;
        if (Root_t* r = rootState(widget)) {
            r->rectsDirty = r->drawDirty = true;
        }
    }
}

void CGui::setScroll(WidgetId_t widget, glm::vec2 offset) {
    const uint32_t i = resolve(widget);
    if (i == kNone || (m_widgets[i].type != EWidget::kScrollView && m_widgets[i].type != EWidget::kList)) {
        return;
    }
    if (m_widgets[i].scroll != offset) {
        m_widgets[i].scroll = offset;
        if (Root_t* r = rootState(i)) {
            r->rectsDirty = r->drawDirty = true;
        }
    }
    clampScroll(i);
}

void CGui::scrollBy(uint32_t widget, glm::vec2 delta) { setScroll(idOf(widget), m_widgets[widget].scroll + delta); }

glm::vec2 CGui::scroll(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    return i == kNone ? glm::vec2{0.0f} : m_widgets[i].scroll;
}

void CGui::setListRows(WidgetId_t list, int64_t count, float rowHeight) {
    const uint32_t i = resolve(list);
    if (i == kNone || m_widgets[i].type != EWidget::kList || count < 0 || rowHeight <= 0.0f) {
        return;
    }
    Extra_t& e = extra(i);
    const bool heightChanged = e.rowHeight != rowHeight;
    e.rowCount = count;
    e.rowHeight = rowHeight;
    e.first = e.last = -1;  // place the rows again
    e.rebindAll = true;
    if (heightChanged) {
        for (uint32_t row : e.rows) {
            applyLayoutStyle(row);
        }
    }
    markLayout(i);
}

void CGui::setRowBinder(WidgetId_t list, GuiRowBindFn bind, void* user) {
    const uint32_t i = resolve(list);
    if (i == kNone || m_widgets[i].type != EWidget::kList) {
        return;
    }
    Extra_t& e = extra(i);
    e.bind = bind;
    e.bindUser = user;
}

void CGui::refreshList(WidgetId_t list) {
    const uint32_t i = resolve(list);
    if (i != kNone && m_widgets[i].type == EWidget::kList) {
        Extra_t& e = extra(i);
        e.rebindAll = true;
        e.first = e.last = -1;
    }
}

int64_t CGui::rowIndexOf(WidgetId_t row) const {
    const uint32_t i = resolve(row);
    return i != kNone && (m_widgets[i].flags & kFlagListRow) != 0 ? m_widgets[i].selected : -1;
}

void CGui::setMaxLength(WidgetId_t input, uint32_t codepoints) {
    const uint32_t i = resolve(input);
    if (i != kNone && m_widgets[i].type == EWidget::kTextInput) {
        extra(i).maxLength = codepoints;
    }
}

void CGui::setPassword(WidgetId_t input, bool password) {
    const uint32_t i = resolve(input);
    if (i != kNone && m_widgets[i].type == EWidget::kTextInput) {
        extra(i).password = password;
        markDraw(i);
    }
}

void CGui::setPlaceholder(WidgetId_t input, std::string_view utf8) {
    const uint32_t i = resolve(input);
    if (i != kNone && m_widgets[i].type == EWidget::kTextInput) {
        extra(i).placeholder = utf8;
        markDraw(i);
    }
}

void CGui::setSelection(WidgetId_t input, uint32_t anchor, uint32_t caret) {
    const uint32_t i = resolve(input);
    if (i == kNone || m_widgets[i].type != EWidget::kTextInput) {
        return;
    }
    const std::string& text = m_widgets[i].text;
    // Snap into the text and onto a codepoint start.
    auto snap = [&text](uint32_t offset) {
        offset = std::min(offset, static_cast<uint32_t>(text.size()));
        while (offset > 0 && offset < text.size() && continuation(text[offset])) {
            --offset;
        }
        return offset;
    };
    Extra_t& e = extra(i);
    e.anchor = snap(anchor);
    e.caret = snap(caret);
    keepCaretVisible(i);
    markDraw(i);
}

glm::uvec2 CGui::selection(WidgetId_t input) const {
    const uint32_t i = resolve(input);
    if (i == kNone || m_widgets[i].extra == kNone) {
        return glm::uvec2{0};
    }
    const Extra_t& e = m_extras[m_widgets[i].extra];
    return glm::uvec2{e.anchor, e.caret};
}

void CGui::setCustomDraw(WidgetId_t widget, GuiCustomDrawFn draw, void* user) {
    const uint32_t i = resolve(widget);
    if (i == kNone || m_widgets[i].type != EWidget::kCustom) {
        return;
    }
    Extra_t& e = extra(i);
    e.draw = draw;
    e.drawUser = user;
    markDraw(i);
}

// ---------------------------------------------------------------------------
// Text editing
// ---------------------------------------------------------------------------
void CGui::deleteSelection(uint32_t input) {
    Extra_t& e = extra(input);
    const uint32_t lo = std::min(e.anchor, e.caret);
    const uint32_t hi = std::max(e.anchor, e.caret);
    if (lo != hi) {
        m_widgets[input].text.erase(lo, hi - lo);
    }
    e.anchor = e.caret = lo;
}

void CGui::insertText(uint32_t input, std::string_view utf8) {
    // One line: control characters (new lines, tabs) are dropped.
    std::string clean;
    clean.reserve(utf8.size());
    for (char c : utf8) {
        if (static_cast<uint8_t>(c) >= 0x20u && c != 0x7F) {
            clean.push_back(c);
        }
    }
    deleteSelection(input);
    Extra_t& e = extra(input);
    std::string& text = m_widgets[input].text;
    if (e.maxLength > 0) {
        const uint32_t room = e.maxLength > codepointCount(text) ? e.maxLength - codepointCount(text) : 0;
        uint32_t end = 0;
        for (uint32_t n = 0; n < room && end < clean.size(); ++n) {
            end = nextCodepoint(clean, end);
        }
        clean.resize(end);
    }
    if (clean.empty()) {
        markDraw(input);
        return;
    }
    text.insert(e.caret, clean);
    e.caret += static_cast<uint32_t>(clean.size());
    e.anchor = e.caret;
    pushEvent(GuiEvent_t{.type = EGuiEvent::kTextChanged, .text = text}, input);
    writeBack(input, EGuiBind::kText);
    keepCaretVisible(input);
    markDraw(input);
}

uint32_t CGui::caretFromPoint(uint32_t input, glm::vec2 point) {
    const Widget_t& w = m_widgets[input];
    const Extra_t& e = m_extras[w.extra];
    const Draw2DRect_t c = contentRect(input);
    Shown_t shown = shownText(w, e);
    const TextLayout_t layout = layoutText(input, shown.text, 0.0f);
    const glm::vec2 origin{c.x - e.textScroll, c.y + (c.height - layout.height) * 0.5f};
    const glm::vec2 local{point.x - origin.x, std::clamp(point.y - origin.y, 0.0f, std::max(0.0f, layout.height - 1.0f))};
    return fromShown(w, e, m_text->hitTest(layout, local));
}

void CGui::keepCaretVisible(uint32_t input) {
    const Widget_t& w = m_widgets[input];
    Extra_t& e = m_extras[w.extra];
    const Draw2DRect_t c = contentRect(input);
    if (c.width <= 0.0f) {
        return;
    }
    const Shown_t shown = shownText(w, e);
    const TextLayout_t layout = layoutText(input, shown.text, 0.0f);
    const float x = m_text->caret(layout, shown.caret).x;
    if (x - e.textScroll > c.width - 1.0f) {
        e.textScroll = x - c.width + 1.0f;
    } else if (x - e.textScroll < 0.0f) {
        e.textScroll = x;
    }
    e.textScroll = std::max(0.0f, std::min(e.textScroll, std::max(0.0f, layout.width - c.width + 1.0f)));
}

// ---------------------------------------------------------------------------
// Dropdown and tabs geometry
// ---------------------------------------------------------------------------
Draw2DRect_t CGui::dropdownPopupRect(uint32_t dropdown) const {
    const Widget_t& w = m_widgets[dropdown];
    const float k = scaleOf(dropdown);
    const Style_t& s = w.resolved;
    const float size = s.fontSize.has_value() ? px(*s.fontSize, k) : 16.0f * k;
    const float line = std::round(size * s.lineHeight.value_or(1.2f));
    const auto count = static_cast<float>(w.extra != kNone ? m_extras[w.extra].items.size() : 0);
    return Draw2DRect_t{.x = w.rect.x, .y = w.rect.y + w.rect.height, .width = w.rect.width,
                        .height = count * line + 12.0f * k};
}

float CGui::tabHeaderHeight(uint32_t tabs) const {
    const Style_t& s = m_widgets[tabs].resolved;
    const float k = scaleOf(tabs);
    const float size = s.fontSize.has_value() ? px(*s.fontSize, k) : 16.0f * k;
    return std::round(size * s.lineHeight.value_or(1.2f)) + 12.0f * k;
}

int64_t CGui::tabAt(uint32_t tabs, glm::vec2 point) {
    const Widget_t& w = m_widgets[tabs];
    const auto count = static_cast<int64_t>(m_extras[w.extra].items.size());
    if (count == 0 || point.y < w.rect.y || point.y >= w.rect.y + tabHeaderHeight(tabs) || w.rect.width <= 0.0f) {
        return -1;
    }
    const auto index = static_cast<int64_t>((point.x - w.rect.x) / (w.rect.width / static_cast<float>(count)));
    return index >= 0 && index < count ? index : -1;
}

// ---------------------------------------------------------------------------
// Lists (virtualized): only the rows that can be seen exist; the rest are spare widgets kept hidden for reuse.
// ---------------------------------------------------------------------------
bool CGui::updateList(uint32_t list) {
    if (!effectivelyVisible(list)) {
        return false;
    }
    const Widget_t& w = m_widgets[list];
    Extra_t& e = m_extras[w.extra];
    if (e.rowHeight <= 0.0f) {
        return false;
    }
    const float rowHeight = e.rowHeight * scaleOf(list);
    const float top = contentRect(list).y - w.rect.y;  // padding + border above the first row
    const int64_t first = std::clamp(static_cast<int64_t>(std::floor((w.scroll.y - top) / rowHeight)), int64_t{0}, e.rowCount);
    const int64_t last = std::clamp(static_cast<int64_t>(std::ceil((w.scroll.y + w.rect.height) / rowHeight)), first, e.rowCount);
    if (first == e.first && last == e.last && !e.rebindAll) {
        return false;
    }
    const bool rebindAll = e.rebindAll;
    e.first = first;
    e.last = last;
    e.rebindAll = false;

    // Rows that left the view become spare.
    for (std::size_t r = 0; r < e.rows.size();) {
        const uint32_t row = e.rows[r];
        const int64_t index = m_widgets[row].selected;
        if (index < first || index >= last) {
            m_widgets[row].flags &= ~kFlagVisible;
            applyLayoutStyle(row);
            e.spareRows.push_back(row);
            e.rows[r] = e.rows.back();
            e.rows.pop_back();
        } else {
            if (rebindAll) {
                m_binds.push_back(Bind_t{.list = list, .row = row, .index = index, .created = false});
            }
            ++r;
        }
    }
    // Rows that came into view: a spare one, or a new one.
    for (int64_t index = first; index < last; ++index) {
        const bool present = std::ranges::any_of(m_extras[m_widgets[list].extra].rows,
                                                 [this, index](uint32_t row) { return m_widgets[row].selected == index; });
        if (present) {
            continue;
        }
        bool created = false;
        uint32_t row = kNone;
        Extra_t& x = m_extras[m_widgets[list].extra];
        if (!x.spareRows.empty()) {
            row = x.spareRows.back();
            x.spareRows.pop_back();
        } else {
            row = createWidget(EWidget::kPanel, list);  // may grow m_extras: no Extra_t& is held across it
            created = true;
        }
        Widget_t& r = m_widgets[row];
        r.flags |= kFlagListRow | kFlagVisible;
        r.selected = index;
        applyLayoutStyle(row);
        m_extras[m_widgets[list].extra].rows.push_back(row);
        if (created && m_extras[m_widgets[list].extra].rowTemplate != nullptr) {
            const std::shared_ptr<const ScreenNode_t> rowTemplate = m_extras[m_widgets[list].extra].rowTemplate;
            buildRow(row, *rowTemplate);  // may grow m_extras / m_widgets
        }
        m_binds.push_back(Bind_t{.list = list, .row = row, .index = index, .created = created});
    }
    markLayout(list);
    m_bindings.markDirty();  // bindings inside the rows show other data rows now
    return true;
}

bool CGui::updateLists(Root_t& root) {
    bool changed = false;
    for (std::size_t n = 0; n < m_lists.size(); ++n) {
        if (m_widgets[m_lists[n]].root == root.widget) {
            changed = updateList(m_lists[n]) || changed;
        }
    }
    return changed;
}

void CGui::runBinds() {
    // Callbacks may create or destroy widgets: everything is looked up again by id.
    for (std::size_t n = 0; n < m_binds.size(); ++n) {
        const Bind_t bind = m_binds[n];
        const WidgetId_t list = idOf(bind.list);
        const WidgetId_t row = idOf(bind.row);
        if (!list.valid() || !row.valid()) {
            continue;
        }
        const Extra_t& e = m_extras[m_widgets[bind.list].extra];
        if (e.bind != nullptr) {
            e.bind(list, row, bind.index, bind.created, e.bindUser);
        } else {
            pushEvent(GuiEvent_t{.type = EGuiEvent::kRowBind, .target = row, .index = bind.index, .created = bind.created},
                      bind.list);
        }
    }
    m_binds.clear();
}

bool CGui::clampScrolls(Root_t& root) {
    bool changed = false;
    for (uint32_t i = 1; i < m_widgets.size(); ++i) {
        const Widget_t& w = m_widgets[i];
        if (w.alive && w.root == root.widget && (w.type == EWidget::kScrollView || w.type == EWidget::kList)) {
            const glm::vec2 before = w.scroll;
            clampScroll(i);
            changed = changed || m_widgets[i].scroll != before;
        }
    }
    return changed;
}

// ---------------------------------------------------------------------------
// Tooltips
// ---------------------------------------------------------------------------
uint32_t CGui::tooltipOf(uint32_t widget) const {
    for (uint32_t c = m_widgets[widget].firstChild; c != kNone; c = m_widgets[c].next) {
        if (m_widgets[c].type == EWidget::kTooltip) {
            return c;
        }
    }
    return kNone;
}

void CGui::updateTooltips(float dt) {
    uint32_t owner = kNone;
    for (uint32_t n = m_hovered; n != kNone; n = m_widgets[n].parent) {
        if (tooltipOf(n) != kNone) {
            owner = n;
            break;
        }
    }
    auto show = [this](uint32_t tip, bool on) {
        Widget_t& t = m_widgets[tip];
        const bool now = (t.flags & kFlagVisible) != 0;
        if (now == on) {
            return;
        }
        t.flags = on ? (t.flags | kFlagVisible | kFlagOverlay) : (t.flags & ~(kFlagVisible | kFlagOverlay));
        applyLayoutStyle(tip);
        markLayout(tip);
    };
    if (owner != m_tooltipOwner) {
        if (m_tooltipOwner != kNone && m_widgets[m_tooltipOwner].alive && tooltipOf(m_tooltipOwner) != kNone) {
            show(tooltipOf(m_tooltipOwner), false);
        }
        m_tooltipOwner = owner;
        m_tooltipTime = 0.0f;
    }
    if (owner == kNone) {
        return;
    }
    const uint32_t tip = tooltipOf(owner);
    if (m_pressed != kNone) {
        m_tooltipTime = 0.0f;
    } else {
        m_tooltipTime += dt;
    }
    const bool due = m_tooltipTime >= m_tooltipDelay;
    if (due && (m_widgets[tip].flags & kFlagVisible) == 0) {
        const float k = scaleOf(owner);
        const Draw2DRect_t& r = m_widgets[owner].rect;
        m_widgets[tip].scroll = m_pointer - glm::vec2{r.x, r.y} + glm::vec2{12.0f * k, 18.0f * k};
    }
    show(tip, due);
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------
void CGui::resetCaret() {
    m_caretTime = 0.0f;
    if (!m_caretOn) {
        m_caretOn = true;
        if (m_focused != kNone) {
            markDraw(m_focused);
        }
    }
}

namespace {
// The caret of a focused text input blinks (each phase rebuilds that root's list once).
void blinkCaret(CGui& gui, float dt) {
    if (gui.m_focused == kNone || gui.at(gui.m_focused).type != EWidget::kTextInput || gui.m_caretBlink <= 0.0f) {
        gui.m_caretTime = 0.0f;
        gui.m_caretOn = true;
        return;
    }
    gui.m_caretTime += dt;
    if (gui.m_caretTime >= gui.m_caretBlink) {
        gui.m_caretTime = std::fmod(gui.m_caretTime, gui.m_caretBlink);
        gui.m_caretOn = !gui.m_caretOn;
        gui.markDraw(gui.m_focused);
    }
}
}  // namespace

void CGui::update(float dt) {
    m_stats.dirtyLayouts = 0;
    m_stats.stylesResolved = 0;
    m_stats.bindingsApplied = 0;
    if (!m_initialized) {
        return;
    }
    if (m_vars != nullptr) {
        const float scale = m_vars->getFloat("gui_scale");
        m_tooltipDelay = m_vars->getFloat("gui_tooltip_delay");
        m_caretBlink = m_vars->getFloat("gui_caret_blink");
        m_files.setHotReload(m_vars->getBool("gui_hot_reload"));
        const bool bounds = m_vars->getBool("gui_debug_bounds");
        if (scale > 0.0f && scale != m_guiScale) {
            m_guiScale = scale;
            markAllStyles();
        }
        if (bounds != m_debugBounds) {
            m_debugBounds = bounds;
            for (Root_t& r : m_roots) {
                r.drawDirty = true;
            }
        }
    }
    m_files.pump(*this);
    updateTooltips(dt);
    blinkCaret(*this, dt);
    m_animations.advance(*this, dt);
    // Bindings -> styles -> layout -> list rows; rows that were placed or filled need one more round. Three rounds at
    // most.
    for (int round = 0; round < 3; ++round) {
        bool again = false;
        if (m_bindings.dirty()) {
            m_stats.bindingsApplied += m_bindings.apply(*this);
        }
        for (std::size_t r = 0; r < m_roots.size(); ++r) {
            if (m_roots[r].stylesDirty) {
                resolveStyles(m_roots[r]);
            }
            layoutRoot(m_roots[r]);
            if (clampScrolls(m_roots[r])) {
                layoutRoot(m_roots[r]);
            }
            again = updateLists(m_roots[r]) || again;
        }
        if (!m_binds.empty()) {
            runBinds();
        }
        if (!again) {
            break;
        }
    }
    m_animations.dropFinishedTracks();
    uint32_t count = 0;
    for (uint32_t w = 1; w < m_widgets.size(); ++w) {
        count += m_widgets[w].alive ? 1u : 0u;
    }
    m_stats.widgets = count;
    m_stats.animations = m_animations.running();
}

}  // namespace zigzag::gui
