#include "engine/gui/gui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>
#include <type_traits>

// gui.dll: data binding (named models of values the game sets; bound widget properties follow them, two-way for the
// value widgets) and text sources (localization of "#key" texts through the game's callback).
namespace zigzag::gui {
namespace {

[[nodiscard]] uint32_t findModel(const std::vector<Model_t>& models, std::string_view name) {
    for (std::size_t i = 0; i < models.size(); ++i) {
        if (models[i].name == name) {
            return static_cast<uint32_t>(i);
        }
    }
    return kNone;
}

[[nodiscard]] uint32_t findKey(const Model_t& model, std::string_view key) {
    for (std::size_t i = 0; i < model.keys.size(); ++i) {
        if (model.keys[i] == key) {
            return static_cast<uint32_t>(i);
        }
    }
    return kNone;
}

Model_t& modelNamed(std::vector<Model_t>& models, std::string_view name) {
    const uint32_t i = findModel(models, name);
    if (i != kNone) {
        return models[i];
    }
    models.push_back(Model_t{.name = std::string{name}});
    return models.back();
}

uint32_t keyNamed(Model_t& model, std::string_view key) {
    const uint32_t i = findKey(model, key);
    if (i != kNone) {
        return i;
    }
    model.keys.emplace_back(key);
    model.values.emplace_back(false);
    model.versions.push_back(0);
    for (std::vector<GuiValue_t>& row : model.rows) {
        row.emplace_back(false);
    }
    for (std::vector<uint64_t>& row : model.rowVersions) {
        row.push_back(0);
    }
    return static_cast<uint32_t>(model.keys.size() - 1);
}

[[nodiscard]] float toFloat(const GuiValue_t& v) {
    if (const auto* b = std::get_if<bool>(&v)) return *b ? 1.0f : 0.0f;
    if (const auto* i = std::get_if<int64_t>(&v)) return static_cast<float>(*i);
    if (const auto* f = std::get_if<float>(&v)) return *f;
    if (const auto* s = std::get_if<std::string>(&v)) {
        return std::strtof(s->c_str(), nullptr);
    }
    return 0.0f;
}

[[nodiscard]] bool toBool(const GuiValue_t& v) {
    if (const auto* s = std::get_if<std::string>(&v)) return !s->empty();
    if (const auto* c = std::get_if<GuiRgba_t>(&v)) return c->rgba != 0;
    return toFloat(v) != 0.0f;
}

[[nodiscard]] uint32_t toColor(const GuiValue_t& v) {
    if (const auto* c = std::get_if<GuiRgba_t>(&v)) return c->rgba;
    if (const auto* i = std::get_if<int64_t>(&v)) return static_cast<uint32_t>(*i);
    return 0;
}

// The value as text through a std::format string ("" = plain). A bad format shows the plain value.
[[nodiscard]] std::string toText(const GuiValue_t& v, const std::string& format) {
    return std::visit(
        [&format](const auto& value) -> std::string {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, GuiRgba_t>) {
                const uint32_t c = value.rgba;
                return std::format("#{:02x}{:02x}{:02x}{:02x}", c & 0xFFu, (c >> 8) & 0xFFu, (c >> 16) & 0xFFu, c >> 24);
            } else {
                if (!format.empty()) {
                    try {
                        return std::vformat(format, std::make_format_args(value));
                    } catch (const std::format_error&) {
                        // falls through to the plain value
                    }
                }
                if constexpr (std::is_same_v<T, std::string>) {
                    return value;
                } else {
                    return std::format("{}", value);
                }
            }
        },
        v);
}

// The data row a widget inside a list row shows (-1: not in a row).
[[nodiscard]] int64_t rowOf(const CGui& gui, uint32_t widget) {
    for (uint32_t n = widget; n != kNone; n = gui.at(n).parent) {
        if ((gui.at(n).flags & kFlagListRow) != 0) {
            return gui.at(n).selected;
        }
    }
    return -1;
}

}  // namespace

// ---------------------------------------------------------------------------
// Models
// ---------------------------------------------------------------------------
void CGui::setValue(std::string_view model, std::string_view key, const GuiValue_t& value) {
    if (m_initialized) {
        m_bindings.setValue(model, key, value);
    }
}

std::optional<GuiValue_t> CGui::modelValue(std::string_view model, std::string_view key) const {
    return m_bindings.modelValue(model, key);
}

void CGui::setRowCount(std::string_view model, int64_t count) {
    if (m_initialized) {
        m_bindings.setRowCount(model, count);
    }
}

void CGui::setRowValue(std::string_view model, int64_t row, std::string_view key, const GuiValue_t& value) {
    if (m_initialized) {
        m_bindings.setRowValue(model, row, key, value);
    }
}

std::optional<GuiValue_t> CGui::rowValue(std::string_view model, int64_t row, std::string_view key) const {
    return m_bindings.rowValue(model, row, key);
}

void CGuiBindings::setValue(std::string_view model, std::string_view key, const GuiValue_t& value) {
    if (model.empty() || key.empty()) {
        return;
    }
    Model_t& m = modelNamed(m_models, model);
    const uint32_t k = keyNamed(m, key);
    if (m.versions[k] != 0 && m.values[k] == value) {
        return;  // unchanged: nothing to touch
    }
    m.values[k] = value;
    m.versions[k] = ++m_valueVersion;
    m_dirty = true;
}

std::optional<GuiValue_t> CGuiBindings::modelValue(std::string_view model, std::string_view key) const {
    const uint32_t m = findModel(m_models, model);
    if (m == kNone) {
        return std::nullopt;
    }
    const uint32_t k = findKey(m_models[m], key);
    if (k == kNone || m_models[m].versions[k] == 0) {
        return std::nullopt;
    }
    return m_models[m].values[k];
}

void CGuiBindings::setRowCount(std::string_view model, int64_t count) {
    if (model.empty() || count < 0) {
        return;
    }
    Model_t& m = modelNamed(m_models, model);
    if (m.rowCount == count) {
        return;
    }
    m.rowCount = count;
    m.rows.resize(static_cast<std::size_t>(count), std::vector<GuiValue_t>(m.keys.size(), GuiValue_t{false}));
    m.rowVersions.resize(static_cast<std::size_t>(count), std::vector<uint64_t>(m.keys.size(), 0));
    m.rowCountVersion = ++m_valueVersion;
    m_dirty = true;
}

void CGuiBindings::setRowValue(std::string_view model, int64_t row, std::string_view key, const GuiValue_t& value) {
    if (model.empty() || key.empty() || row < 0) {
        return;
    }
    Model_t& m = modelNamed(m_models, model);
    if (row >= m.rowCount) {
        return;  // setRowCount first
    }
    const uint32_t k = keyNamed(m, key);
    const auto r = static_cast<std::size_t>(row);
    if (m.rowVersions[r][k] != 0 && m.rows[r][k] == value) {
        return;
    }
    m.rows[r][k] = value;
    m.rowVersions[r][k] = ++m_valueVersion;
    m_dirty = true;
}

std::optional<GuiValue_t> CGuiBindings::rowValue(std::string_view model, int64_t row, std::string_view key) const {
    const uint32_t m = findModel(m_models, model);
    if (m == kNone || row < 0 || row >= m_models[m].rowCount) {
        return std::nullopt;
    }
    const uint32_t k = findKey(m_models[m], key);
    const auto r = static_cast<std::size_t>(row);
    if (k == kNone || m_models[m].rowVersions[r][k] == 0) {
        return std::nullopt;
    }
    return m_models[m].rows[r][k];
}

// ---------------------------------------------------------------------------
// Bindings
// ---------------------------------------------------------------------------
bool CGui::bind(WidgetId_t widget, EGuiBind what, std::string_view model, std::string_view key, std::string_view format) {
    return m_bindings.bind(*this, widget, what, model, key, format);
}

void CGui::unbind(WidgetId_t widget, EGuiBind what) { m_bindings.unbind(*this, widget, what); }

void CGui::writeBack(uint32_t widget, EGuiBind what) { m_bindings.writeBack(*this, widget, what); }

bool CGuiBindings::bind(CGui& gui, WidgetId_t widget, EGuiBind what, std::string_view model, std::string_view key,
                        std::string_view format) {
    const uint32_t i = gui.resolve(widget);
    if (i == kNone || model.empty() || (key.empty() && what != EGuiBind::kRows)) {
        return false;
    }
    Model_t& m = modelNamed(m_models, model);
    const auto modelIndex = static_cast<uint32_t>(&m - m_models.data());
    const uint32_t k = key.empty() ? 0 : keyNamed(m, key);
    std::erase_if(m_bindings, [i, what](const Binding_t& b) { return b.widget == i && b.what == what; });
    m_bindings.push_back(Binding_t{.widget = i, .what = what, .model = modelIndex, .key = k, .format = std::string{format}});
    gui.at(i).flags |= kFlagBound;
    m_dirty = true;
    return true;
}

void CGuiBindings::unbind(const CGui& gui, WidgetId_t widget, EGuiBind what) {
    const uint32_t i = gui.resolve(widget);
    if (i != kNone && (gui.at(i).flags & kFlagBound) != 0) {
        std::erase_if(m_bindings, [i, what](const Binding_t& b) { return b.widget == i && b.what == what; });
    }
}

void CGuiBindings::forget(uint32_t widget) {
    std::erase_if(m_bindings, [widget](const Binding_t& b) { return b.widget == widget; });
}

void CGuiBindings::clear() {
    m_models.clear();
    m_bindings.clear();
    m_dirty = false;
    m_translate = nullptr;
    m_translateUser = nullptr;
}

// Writes every binding whose value (or data row) changed since it was written last. Only those widgets are touched.
uint32_t CGuiBindings::apply(CGui& gui) {
    m_dirty = false;
    uint32_t written = 0;
    // A setter may create widgets (list rows) but never bindings: indices stay valid, references do not.
    for (std::size_t n = 0; n < m_bindings.size(); ++n) {
        const Binding_t b = m_bindings[n];
        const Model_t& m = m_models[b.model];
        const WidgetId_t id = gui.idOf(b.widget);
        if (b.what == EGuiBind::kRows) {
            if (m.rowCount < 0 || b.applied == m.rowCountVersion) {
                continue;
            }
            m_bindings[n].applied = m.rowCountVersion;
            const Widget_t& w = gui.at(b.widget);
            const float rowHeight = w.extra != kNone && gui.m_extras[w.extra].rowHeight > 0.0f ? gui.m_extras[w.extra].rowHeight : 32.0f;
            gui.setListRows(id, m.rowCount, rowHeight);
            ++written;
            continue;
        }
        const int64_t row = m.rowCount >= 0 ? rowOf(gui, b.widget) : -1;
        const GuiValue_t* value = nullptr;
        uint64_t version = 0;
        if (row >= 0 && row < m.rowCount) {
            value = &m.rows[static_cast<std::size_t>(row)][b.key];
            version = m.rowVersions[static_cast<std::size_t>(row)][b.key];
        } else if (row < 0) {
            value = &m.values[b.key];
            version = m.versions[b.key];
        }
        if (value == nullptr || version == 0 || (version == b.applied && row == b.row)) {
            continue;  // never set, or already shown
        }
        m_bindings[n].applied = version;
        m_bindings[n].row = row;
        const GuiValue_t v = *value;  // a copy: setters below may add models' keys
        switch (b.what) {
            case EGuiBind::kText: {
                const std::string format = b.format.empty() ? std::string{} : translated(b.format);
                gui.setTextInternal(b.widget, toText(v, format));
                break;
            }
            case EGuiBind::kValue: gui.setValueInternal(b.widget, toFloat(v), false); break;
            case EGuiBind::kChecked: gui.setCheckedInternal(b.widget, toBool(v), false); break;
            case EGuiBind::kSelected: gui.setSelectedInternal(b.widget, static_cast<int64_t>(std::lround(toFloat(v))), false); break;
            case EGuiBind::kVisible: gui.setVisible(id, toBool(v)); break;
            case EGuiBind::kEnabled: gui.setEnabled(id, toBool(v)); break;
            case EGuiBind::kBackground: gui.setStyle(id, GuiStyle_t{.background = GuiColor_t{.rgba = toColor(v)}}, EGuiState::kNormal); break;
            case EGuiBind::kTextColor: gui.setStyle(id, GuiStyle_t{.textColor = GuiColor_t{.rgba = toColor(v)}}, EGuiState::kNormal); break;
            case EGuiBind::kBorderColor: gui.setStyle(id, GuiStyle_t{.borderColor = GuiColor_t{.rgba = toColor(v)}}, EGuiState::kNormal); break;
            case EGuiBind::kOpacity: gui.setStyle(id, GuiStyle_t{.opacity = toFloat(v)}, EGuiState::kNormal); break;
            case EGuiBind::kRows: break;
        }
        ++written;
    }
    return written;
}

// The user changed a bound value widget: the model takes the new value (keeping the type it had), and this binding
// counts it as shown so it is not written back to the widget.
void CGuiBindings::writeBack(const CGui& gui, uint32_t widget, EGuiBind what) {
    if ((gui.at(widget).flags & kFlagBound) == 0) {
        return;
    }
    for (Binding_t& b : m_bindings) {
        if (b.widget != widget || b.what != what || (what == EGuiBind::kText && !b.format.empty())) {
            continue;
        }
        const Widget_t& w = gui.at(widget);
        Model_t& m = m_models[b.model];
        const int64_t row = m.rowCount >= 0 ? rowOf(gui, widget) : -1;
        if (row >= 0 && row >= m.rowCount) {
            return;  // a row the model no longer has
        }
        GuiValue_t& slot = row >= 0 ? m.rows[static_cast<std::size_t>(row)][b.key] : m.values[b.key];
        uint64_t& version = row >= 0 ? m.rowVersions[static_cast<std::size_t>(row)][b.key] : m.versions[b.key];
        GuiValue_t value;
        switch (what) {
            case EGuiBind::kText: value = w.text; break;
            case EGuiBind::kChecked: value = (w.flags & kFlagChecked) != 0; break;
            case EGuiBind::kSelected: value = w.selected; break;
            default: {  // kValue: keep an int an int
                if (std::holds_alternative<int64_t>(slot)) {
                    value = static_cast<int64_t>(std::lround(w.value));
                } else {
                    value = w.value;
                }
                break;
            }
        }
        if (version != 0 && slot == value) {
            return;
        }
        slot = value;
        version = ++m_valueVersion;
        b.applied = version;
        b.row = row;
        m_dirty = true;  // other widgets bound to the same value follow
        return;
    }
}

// ---------------------------------------------------------------------------
// Text sources and localization
// ---------------------------------------------------------------------------
bool isTextKey(std::string_view text) { return text.size() > 1 && text[0] == '#' && text[1] != '#'; }

std::string CGuiBindings::translated(std::string_view text) const {
    if (text.starts_with("##")) {
        return std::string{text.substr(1)};  // an escaped literal '#'
    }
    if (!isTextKey(text) || m_translate == nullptr) {
        return std::string{text};
    }
    return m_translate(text.substr(1), m_translateUser);
}

void CGui::setTextSource(uint32_t widget, std::string_view utf8) {
    Widget_t& w = m_widgets[widget];
    if (w.type == EWidget::kTextInput) {  // what the player typed is never a key
        w.textKey.clear();
        setTextInternal(widget, utf8);
        return;
    }
    if (isTextKey(utf8)) {
        w.textKey = utf8;
    } else {
        w.textKey.clear();
    }
    setTextInternal(widget, m_bindings.translated(utf8));
}

void CGui::setTranslate(GuiTranslateFn fn, void* user) { m_bindings.setTranslate(fn, user); }

void CGuiBindings::setTranslate(GuiTranslateFn fn, void* user) {
    m_translate = fn;
    m_translateUser = user;
}

void CGui::retranslate() {
    for (uint32_t i = 1; i < m_widgets.size(); ++i) {
        Widget_t& w = m_widgets[i];
        if (!w.alive) {
            continue;
        }
        if (!w.textKey.empty()) {
            const std::string key = w.textKey;
            setTextInternal(i, m_bindings.translated(key));
        }
        if (w.extra != kNone && std::ranges::any_of(m_extras[w.extra].itemSources, &isTextKey)) {
            Extra_t& e = m_extras[w.extra];
            for (std::size_t n = 0; n < e.itemSources.size() && n < e.items.size(); ++n) {
                e.items[n] = m_bindings.translated(e.itemSources[n]);
            }
            if (m_widgets[i].measured) {
                syncMeasure(i);
            }
            markDraw(i);
        }
    }
    m_bindings.retranslateFormats();
}

// Formats of text bindings may be keys too: write them again.
void CGuiBindings::retranslateFormats() {
    for (Binding_t& b : m_bindings) {
        if (b.what == EGuiBind::kText && isTextKey(b.format)) {
            b.applied = 0;
            m_dirty = true;
        }
    }
}

}  // namespace zigzag::gui
