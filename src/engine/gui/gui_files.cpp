#include "engine/gui/gui.hpp"

#include "engine/interface/i_log.hpp"
#include "engine/interface/i_threads.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>

#include <nlohmann/json.hpp>

// gui.dll: screen files and style sheets (JSON, docs/gui.md). A load reads and parses every file in a job (nothing
// blocks the main thread); the parsed result is applied in update(): style sheets first, then the widget tree is
// built through the same calls a game makes. Watched files rebuild their screen in place when gui_hot_reload is on.
// The inspector's describe() is here too: it prints styles with the names of the file format.
namespace zigzag::gui {

// ---------------------------------------------------------------------------
// What a file becomes (plain data, made in the job, read on the main thread)
// ---------------------------------------------------------------------------
struct ScreenBind_t {
    EGuiBind what = EGuiBind::kText;
    std::string model;
    std::string key;
    std::string format;
};

struct ScreenNode_t {
    EWidget type = EWidget::kPanel;
    std::string name;
    std::vector<std::string> classes;
    std::array<std::optional<GuiStyle_t>, kGuiStateCount> styles;  // string views into ScreenDoc_t::strings
    std::optional<std::string> text, placeholder, tab;
    std::optional<glm::vec3> range;  // min, max, step
    std::optional<float> value, rowHeight;
    std::optional<bool> checked, password, visible, enabled, focusable, hitTestable, notify, wrap;
    std::optional<int64_t> selected;
    std::optional<uint32_t> group, columns, maxLength;
    std::optional<uint64_t> userData;
    std::vector<std::string> items;
    std::vector<ScreenBind_t> binds;
    std::string dragType;
    uint64_t dragPayload = 0;
    std::vector<std::string> accept;
    std::array<std::string, 4> neighbors;  // up, down, left, right: names
    std::unique_ptr<ScreenNode_t> row;     // a list's row template
    std::vector<ScreenNode_t> children;
};

namespace {

struct SheetClass_t {
    std::string name;
    std::array<std::optional<GuiStyle_t>, kGuiStateCount> styles;
};

struct SheetAnimation_t {
    std::string name;
    std::vector<GuiKeyframe_t> keys;
};

struct SheetDoc_t {
    std::vector<std::pair<std::string, uint32_t>> colors;
    std::vector<std::pair<std::string, float>> sizes;
    std::vector<Theme_t> themes;
    std::string theme;  // switch to it after loading
    std::vector<SheetClass_t> classes;
    std::vector<SheetAnimation_t> animations;
};

struct ScreenDoc_t {
    std::deque<std::string> strings;  // what the GuiStyle_t string views point at (a deque never moves its items)
    std::deque<std::vector<GuiTransition_t>> transitions;
    std::vector<SheetDoc_t> sheets;  // in order: the sheets a screen names, then its own
    std::optional<ScreenNode_t> root;
};

}  // namespace

struct LoadResult_t {
    uint32_t request = 0;
    uint32_t ticket = 0;
    uint32_t epoch = 0;
    std::shared_ptr<ScreenDoc_t> doc;
    std::vector<std::string> files;
    std::string error;
};

namespace {

using json = nlohmann::json;

template <typename E>
struct Name_t {
    std::string_view name;
    E value;
};

constexpr std::array kDirections{Name_t<EGuiFlexDirection>{"column", EGuiFlexDirection::kColumn},
                                 Name_t<EGuiFlexDirection>{"row", EGuiFlexDirection::kRow},
                                 Name_t<EGuiFlexDirection>{"column-reverse", EGuiFlexDirection::kColumnReverse},
                                 Name_t<EGuiFlexDirection>{"row-reverse", EGuiFlexDirection::kRowReverse}};
constexpr std::array kWraps{Name_t<EGuiWrap>{"nowrap", EGuiWrap::kNoWrap}, Name_t<EGuiWrap>{"wrap", EGuiWrap::kWrap},
                            Name_t<EGuiWrap>{"wrap-reverse", EGuiWrap::kWrapReverse}};
constexpr std::array kJustifies{Name_t<EGuiJustify>{"start", EGuiJustify::kStart}, Name_t<EGuiJustify>{"center", EGuiJustify::kCenter},
                                Name_t<EGuiJustify>{"end", EGuiJustify::kEnd},
                                Name_t<EGuiJustify>{"space-between", EGuiJustify::kSpaceBetween},
                                Name_t<EGuiJustify>{"space-around", EGuiJustify::kSpaceAround},
                                Name_t<EGuiJustify>{"space-evenly", EGuiJustify::kSpaceEvenly}};
constexpr std::array kAligns{Name_t<EGuiAlign>{"auto", EGuiAlign::kAuto},       Name_t<EGuiAlign>{"start", EGuiAlign::kStart},
                             Name_t<EGuiAlign>{"center", EGuiAlign::kCenter},   Name_t<EGuiAlign>{"end", EGuiAlign::kEnd},
                             Name_t<EGuiAlign>{"stretch", EGuiAlign::kStretch}, Name_t<EGuiAlign>{"baseline", EGuiAlign::kBaseline},
                             Name_t<EGuiAlign>{"space-between", EGuiAlign::kSpaceBetween},
                             Name_t<EGuiAlign>{"space-around", EGuiAlign::kSpaceAround}};
constexpr std::array kPositions{Name_t<EGuiPosition>{"relative", EGuiPosition::kRelative},
                                Name_t<EGuiPosition>{"absolute", EGuiPosition::kAbsolute}};
constexpr std::array kTextAligns{Name_t<EGuiTextAlign>{"start", EGuiTextAlign::kStart},
                                 Name_t<EGuiTextAlign>{"center", EGuiTextAlign::kCenter},
                                 Name_t<EGuiTextAlign>{"end", EGuiTextAlign::kEnd}};
constexpr std::array kStates{Name_t<EGuiState>{":hover", EGuiState::kHover}, Name_t<EGuiState>{":focused", EGuiState::kFocused},
                             Name_t<EGuiState>{":checked", EGuiState::kChecked}, Name_t<EGuiState>{":pressed", EGuiState::kPressed},
                             Name_t<EGuiState>{":disabled", EGuiState::kDisabled}};
constexpr std::array kEases{Name_t<EGuiEase>{"linear", EGuiEase::kLinear}, Name_t<EGuiEase>{"ease-in", EGuiEase::kEaseIn},
                            Name_t<EGuiEase>{"ease-out", EGuiEase::kEaseOut}, Name_t<EGuiEase>{"ease-in-out", EGuiEase::kEaseInOut}};
constexpr std::array kBinds{Name_t<EGuiBind>{"text", EGuiBind::kText},         Name_t<EGuiBind>{"value", EGuiBind::kValue},
                            Name_t<EGuiBind>{"checked", EGuiBind::kChecked},   Name_t<EGuiBind>{"selected", EGuiBind::kSelected},
                            Name_t<EGuiBind>{"visible", EGuiBind::kVisible},   Name_t<EGuiBind>{"enabled", EGuiBind::kEnabled},
                            Name_t<EGuiBind>{"background", EGuiBind::kBackground}, Name_t<EGuiBind>{"textColor", EGuiBind::kTextColor},
                            Name_t<EGuiBind>{"borderColor", EGuiBind::kBorderColor}, Name_t<EGuiBind>{"opacity", EGuiBind::kOpacity},
                            Name_t<EGuiBind>{"rows", EGuiBind::kRows}};
constexpr std::array<std::string_view, 4> kNavNames{"up", "down", "left", "right"};

template <typename E, std::size_t N>
[[nodiscard]] std::optional<E> lookup(const std::array<Name_t<E>, N>& table, std::string_view name) {
    for (const Name_t<E>& entry : table) {
        if (entry.name == name) {
            return entry.value;
        }
    }
    return std::nullopt;
}

template <typename E, std::size_t N>
[[nodiscard]] std::string_view labelOf(const std::array<Name_t<E>, N>& table, E value) {
    for (const Name_t<E>& entry : table) {
        if (entry.value == value) {
            return entry.name;
        }
    }
    return "?";
}

template <typename T>
struct Field_t {
    std::string_view name;
    std::optional<T> GuiStyle_t::*member;
};

constexpr std::array kLengthFields{
    Field_t<GuiLength_t>{"width", &GuiStyle_t::width},         Field_t<GuiLength_t>{"height", &GuiStyle_t::height},
    Field_t<GuiLength_t>{"minWidth", &GuiStyle_t::minWidth},   Field_t<GuiLength_t>{"minHeight", &GuiStyle_t::minHeight},
    Field_t<GuiLength_t>{"maxWidth", &GuiStyle_t::maxWidth},   Field_t<GuiLength_t>{"maxHeight", &GuiStyle_t::maxHeight},
    Field_t<GuiLength_t>{"flexBasis", &GuiStyle_t::flexBasis}, Field_t<GuiLength_t>{"gap", &GuiStyle_t::gap},
    Field_t<GuiLength_t>{"borderWidth", &GuiStyle_t::borderWidth}, Field_t<GuiLength_t>{"cornerRadius", &GuiStyle_t::cornerRadius},
    Field_t<GuiLength_t>{"fontSize", &GuiStyle_t::fontSize}};
constexpr std::array kEdgeFields{Field_t<GuiEdges_t>{"margin", &GuiStyle_t::margin},
                                 Field_t<GuiEdges_t>{"padding", &GuiStyle_t::padding},
                                 Field_t<GuiEdges_t>{"inset", &GuiStyle_t::inset}};
constexpr std::array kColorFields{Field_t<GuiColor_t>{"background", &GuiStyle_t::background},
                                  Field_t<GuiColor_t>{"borderColor", &GuiStyle_t::borderColor},
                                  Field_t<GuiColor_t>{"imageTint", &GuiStyle_t::imageTint},
                                  Field_t<GuiColor_t>{"textColor", &GuiStyle_t::textColor}};
constexpr std::array kFloatFields{Field_t<float>{"flexGrow", &GuiStyle_t::flexGrow}, Field_t<float>{"flexShrink", &GuiStyle_t::flexShrink},
                                  Field_t<float>{"opacity", &GuiStyle_t::opacity}, Field_t<float>{"lineHeight", &GuiStyle_t::lineHeight}};
constexpr std::array kBoolFields{Field_t<bool>{"clip", &GuiStyle_t::clip}, Field_t<bool>{"textWrap", &GuiStyle_t::textWrap},
                                 Field_t<bool>{"ellipsis", &GuiStyle_t::ellipsis}};

// Parsing state of one file: the first error wins, with the JSON path of the place ("file: /root/children/2: ...").
struct Context_t {
    ScreenDoc_t& doc;
    std::string file;
    std::string error;

    bool fail(const std::string& where, std::string_view what) {
        if (error.empty()) {
            error = std::format("{}: {}: {}", file, where.empty() ? std::string{"/"} : where, what);
        }
        return false;
    }

    std::string_view keep(std::string text) {
        doc.strings.push_back(std::move(text));
        return doc.strings.back();
    }
};

[[nodiscard]] std::optional<float> numberOf(std::string_view text) {
    float value = 0.0f;
    const std::string copy{text};
    char* end = nullptr;
    value = std::strtof(copy.c_str(), &end);
    if (copy.empty() || end != copy.c_str() + copy.size()) {
        return std::nullopt;
    }
    return value;
}

// An array of exactly `count` numbers.
[[nodiscard]] bool numbers(const json& v, std::size_t count) {
    if (!v.is_array() || v.size() != count) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (!v[i].is_number()) {
            return false;
        }
    }
    return true;
}

bool readFloat(Context_t& ctx, const json& v, const std::string& at, float& out) {
    if (!v.is_number()) {
        return ctx.fail(at, "expected a number");
    }
    out = v.get<float>();
    return true;
}

bool readBool(Context_t& ctx, const json& v, const std::string& at, bool& out) {
    if (!v.is_boolean()) {
        return ctx.fail(at, "expected true or false");
    }
    out = v.get<bool>();
    return true;
}

bool readString(Context_t& ctx, const json& v, const std::string& at, std::string& out) {
    if (!v.is_string()) {
        return ctx.fail(at, "expected a string");
    }
    out = v.get<std::string>();
    return true;
}

bool readUnsigned(Context_t& ctx, const json& v, const std::string& at, uint64_t& out) {
    if (!v.is_number_unsigned() && !(v.is_number_integer() && v.get<int64_t>() >= 0)) {
        return ctx.fail(at, "expected a whole number >= 0");
    }
    out = v.get<uint64_t>();
    return true;
}

bool readVec2(Context_t& ctx, const json& v, const std::string& at, glm::vec2& out) {
    if (!v.is_array() || v.size() != 2 || !v[0].is_number() || !v[1].is_number()) {
        return ctx.fail(at, "expected [x, y]");
    }
    out = {v[0].get<float>(), v[1].get<float>()};
    return true;
}

bool readStrings(Context_t& ctx, const json& v, const std::string& at, std::vector<std::string>& out) {
    if (!v.is_array()) {
        return ctx.fail(at, "expected an array of strings");
    }
    for (const json& item : v) {
        if (!item.is_string()) {
            return ctx.fail(at, "expected an array of strings");
        }
        out.push_back(item.get<std::string>());
    }
    return true;
}

template <typename E, std::size_t N>
bool readEnum(Context_t& ctx, const json& v, const std::string& at, const std::array<Name_t<E>, N>& table, std::optional<E>& out) {
    if (v.is_string()) {
        if (const std::optional<E> value = lookup(table, v.get_ref<const std::string&>())) {
            out = value;
            return true;
        }
    }
    std::string names;
    for (const Name_t<E>& entry : table) {
        names += names.empty() ? "" : ", ";
        names += entry.name;
    }
    return ctx.fail(at, "expected one of: " + names);
}

// 12 (dp), "auto", "50%", "$name" (a theme size).
bool readLength(Context_t& ctx, const json& v, const std::string& at, GuiLength_t& out) {
    if (v.is_number()) {
        out = dp(v.get<float>());
        return true;
    }
    if (v.is_string()) {
        const std::string& s = v.get_ref<const std::string&>();
        if (s == "auto") {
            out = autoLength();
            return true;
        }
        if (s.size() > 1 && s.front() == '$') {
            out = sizeVar(ctx.keep(s.substr(1)));
            return true;
        }
        if (s.size() > 1 && s.back() == '%') {
            if (const std::optional<float> value = numberOf(std::string_view{s}.substr(0, s.size() - 1))) {
                out = percent(*value);
                return true;
            }
        }
    }
    return ctx.fail(at, "expected a length: a number (dp), \"auto\", \"N%\" or \"$size\"");
}

// "#rrggbb", "#rrggbbaa" or [r, g, b(, a)] 0..255.
std::optional<uint32_t> colorOf(const json& v) {
    if (v.is_string()) {
        const std::string& s = v.get_ref<const std::string&>();
        if ((s.size() != 7 && s.size() != 9) || s.front() != '#') {
            return std::nullopt;
        }
        std::array<uint8_t, 4> c{0, 0, 0, 255};
        for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
            unsigned value = 0;
            const auto [end, error] = std::from_chars(s.data() + 1 + i, s.data() + 3 + i, value, 16);
            if (error != std::errc{} || end != s.data() + 3 + i) {
                return std::nullopt;
            }
            c[i / 2] = static_cast<uint8_t>(value);
        }
        return packColor(c[0], c[1], c[2], c[3]);
    }
    if (v.is_array() && (v.size() == 3 || v.size() == 4)) {
        std::array<uint8_t, 4> c{0, 0, 0, 255};
        for (std::size_t i = 0; i < v.size(); ++i) {
            if (!v[i].is_number() || v[i].get<float>() < 0.0f || v[i].get<float>() > 255.0f) {
                return std::nullopt;
            }
            c[i] = static_cast<uint8_t>(v[i].get<float>());
        }
        return packColor(c[0], c[1], c[2], c[3]);
    }
    return std::nullopt;
}

bool readColor(Context_t& ctx, const json& v, const std::string& at, GuiColor_t& out) {
    if (v.is_string() && v.get_ref<const std::string&>().size() > 1 && v.get_ref<const std::string&>().front() == '$') {
        out = colorVar(ctx.keep(v.get_ref<const std::string&>().substr(1)));
        return true;
    }
    if (const std::optional<uint32_t> rgba = colorOf(v)) {
        out = GuiColor_t{.rgba = *rgba};
        return true;
    }
    return ctx.fail(at, "expected a colour: \"#rrggbb\", \"#rrggbbaa\", [r, g, b, a] or \"$color\"");
}

// One length for all four, [vertical, horizontal], [left, top, right, bottom], or {"left": .., "top": ..}.
bool readEdges(Context_t& ctx, const json& v, const std::string& at, GuiEdges_t& out) {
    if (v.is_number() || v.is_string()) {
        GuiLength_t all;
        if (!readLength(ctx, v, at, all)) {
            return false;
        }
        out = edges(all);
        return true;
    }
    if (v.is_array() && (v.size() == 2 || v.size() == 4)) {
        std::array<GuiLength_t, 4> l{};
        for (std::size_t i = 0; i < v.size(); ++i) {
            if (!readLength(ctx, v[i], at + "/" + std::to_string(i), l[i])) {
                return false;
            }
        }
        out = v.size() == 2 ? edges(l[0], l[1]) : edges(l[0], l[1], l[2], l[3]);
        return true;
    }
    if (v.is_object()) {
        for (const auto& [key, value] : v.items()) {
            GuiLength_t* edge = key == "left" ? &out.left : key == "top" ? &out.top : key == "right" ? &out.right
                              : key == "bottom" ? &out.bottom : nullptr;
            if (edge == nullptr) {
                return ctx.fail(at + "/" + key, "unknown key (left, top, right, bottom)");
            }
            if (!readLength(ctx, value, at + "/" + key, *edge)) {
                return false;
            }
        }
        return true;
    }
    return ctx.fail(at, "expected edges: a length, [vertical, horizontal], [left, top, right, bottom] or an object");
}

bool readTransform(Context_t& ctx, const json& v, const std::string& at, GuiTransform_t& out) {
    if (!v.is_object()) {
        return ctx.fail(at, "expected {\"translate\": [x, y], \"scale\": s or [x, y], \"rotate\": degrees, \"origin\": [x, y]}");
    }
    for (const auto& [key, value] : v.items()) {
        const std::string where = at + "/" + key;
        if (key == "translate") {
            if (!readVec2(ctx, value, where, out.translate)) return false;
        } else if (key == "origin") {
            if (!readVec2(ctx, value, where, out.origin)) return false;
        } else if (key == "scale") {
            if (value.is_number()) {
                out.scale = glm::vec2{value.get<float>()};
            } else if (!readVec2(ctx, value, where, out.scale)) {
                return false;
            }
        } else if (key == "rotate") {
            if (!readFloat(ctx, value, where, out.rotate)) return false;
        } else {
            return ctx.fail(where, "unknown key (translate, scale, rotate, origin)");
        }
    }
    return true;
}

bool readEasing(Context_t& ctx, const json& v, const std::string& at, GuiEasing_t& out) {
    if (v.is_string()) {
        if (const std::optional<EGuiEase> ease = lookup(kEases, v.get_ref<const std::string&>())) {
            out.ease = *ease;
            return true;
        }
    }
    if (numbers(v, 4)) {
        out.ease = EGuiEase::kCubicBezier;
        out.bezier = {v[0].get<float>(), v[1].get<float>(), v[2].get<float>(), v[3].get<float>()};
        return true;
    }
    return ctx.fail(at, "expected linear, ease-in, ease-out, ease-in-out or [x1, y1, x2, y2]");
}

// [{"property": "background", "duration": 0.2, "delay": 0, "easing": "ease-out"}, ...]
bool readTransitions(Context_t& ctx, const json& v, const std::string& at, std::span<const GuiTransition_t>& out) {
    if (!v.is_array()) {
        return ctx.fail(at, "expected an array of transitions");
    }
    std::vector<GuiTransition_t> list;
    for (std::size_t i = 0; i < v.size(); ++i) {
        const std::string where = at + "/" + std::to_string(i);
        if (!v[i].is_object() || !v[i].contains("property")) {
            return ctx.fail(where, "a transition needs \"property\"");
        }
        GuiTransition_t t;
        for (const auto& [key, value] : v[i].items()) {
            const std::string w = where + "/" + key;
            if (key == "property") {
                const std::optional<EGuiProperty> p = value.is_string() ? propertyFromName(value.get_ref<const std::string&>()) : std::nullopt;
                if (!p) {
                    return ctx.fail(w, "not an animatable property");
                }
                t.property = *p;
            } else if (key == "duration") {
                if (!readFloat(ctx, value, w, t.duration)) return false;
            } else if (key == "delay") {
                if (!readFloat(ctx, value, w, t.delay)) return false;
            } else if (key == "easing") {
                if (!readEasing(ctx, value, w, t.easing)) return false;
            } else {
                return ctx.fail(w, "unknown key (property, duration, delay, easing)");
            }
        }
        list.push_back(t);
    }
    ctx.doc.transitions.push_back(std::move(list));
    out = ctx.doc.transitions.back();
    return true;
}

// One style property. false: an error, or an unknown key.
bool readProperty(Context_t& ctx, const std::string& key, const json& v, const std::string& at, GuiStyle_t& s) {
    for (const auto& f : kLengthFields) {
        if (f.name == key) {
            GuiLength_t l;
            if (!readLength(ctx, v, at, l)) return false;
            s.*f.member = l;
            return true;
        }
    }
    for (const auto& f : kEdgeFields) {
        if (f.name == key) {
            GuiEdges_t e;
            if (!readEdges(ctx, v, at, e)) return false;
            s.*f.member = e;
            return true;
        }
    }
    for (const auto& f : kColorFields) {
        if (f.name == key) {
            GuiColor_t c;
            if (!readColor(ctx, v, at, c)) return false;
            s.*f.member = c;
            return true;
        }
    }
    for (const auto& f : kFloatFields) {
        if (f.name == key) {
            float x = 0.0f;
            if (!readFloat(ctx, v, at, x)) return false;
            s.*f.member = x;
            return true;
        }
    }
    for (const auto& f : kBoolFields) {
        if (f.name == key) {
            bool b = false;
            if (!readBool(ctx, v, at, b)) return false;
            s.*f.member = b;
            return true;
        }
    }
    if (key == "flexDirection") return readEnum(ctx, v, at, kDirections, s.flexDirection);
    if (key == "flexWrap") return readEnum(ctx, v, at, kWraps, s.flexWrap);
    if (key == "justify") return readEnum(ctx, v, at, kJustifies, s.justify);
    if (key == "alignItems") return readEnum(ctx, v, at, kAligns, s.alignItems);
    if (key == "alignSelf") return readEnum(ctx, v, at, kAligns, s.alignSelf);
    if (key == "alignContent") return readEnum(ctx, v, at, kAligns, s.alignContent);
    if (key == "position") return readEnum(ctx, v, at, kPositions, s.position);
    if (key == "textAlign") return readEnum(ctx, v, at, kTextAligns, s.textAlign);
    if (key == "fontFamily") {
        std::string family;
        if (!readString(ctx, v, at, family)) return false;
        s.fontFamily = ctx.keep(std::move(family));
        return true;
    }
    if (key == "transform") {
        GuiTransform_t t;
        if (!readTransform(ctx, v, at, t)) return false;
        s.transform = t;
        return true;
    }
    if (key == "transitions") {
        return readTransitions(ctx, v, at, s.transitions);
    }
    return ctx.fail(at, "unknown style property");
}

// A style object; at its top level ":hover", ":focused", ":checked", ":pressed", ":disabled" hold state styles.
bool readStyle(Context_t& ctx, const json& v, const std::string& at, std::array<std::optional<GuiStyle_t>, kGuiStateCount>& styles) {
    if (!v.is_object()) {
        return ctx.fail(at, "expected a style object");
    }
    GuiStyle_t& normal = styles[0].emplace();
    for (const auto& [key, value] : v.items()) {
        const std::string where = at + "/" + key;
        if (!key.empty() && key.front() == ':') {
            const std::optional<EGuiState> state = lookup(kStates, key);
            if (!state) {
                return ctx.fail(where, "unknown state (:hover, :focused, :checked, :pressed, :disabled)");
            }
            if (!value.is_object()) {
                return ctx.fail(where, "expected a style object");
            }
            GuiStyle_t& s = styles[static_cast<std::size_t>(*state)].emplace();
            for (const auto& [k, x] : value.items()) {
                if (!readProperty(ctx, k, x, where + "/" + k, s)) {
                    return false;
                }
            }
            continue;
        }
        if (!readProperty(ctx, key, value, where, normal)) {
            return false;
        }
    }
    return true;
}

// "model.key", or {"model": .., "key": .., "format": ..}.
bool readBind(Context_t& ctx, EGuiBind what, const json& v, const std::string& at, ScreenBind_t& out) {
    out.what = what;
    if (v.is_string()) {
        const std::string& s = v.get_ref<const std::string&>();
        const std::size_t dot = s.find('.');
        if (what == EGuiBind::kRows && dot == std::string::npos && !s.empty()) {
            out.model = s;
            return true;
        }
        if (dot == std::string::npos || dot == 0 || dot + 1 == s.size()) {
            return ctx.fail(at, "expected \"model.key\"");
        }
        out.model = s.substr(0, dot);
        out.key = s.substr(dot + 1);
        return true;
    }
    if (!v.is_object()) {
        return ctx.fail(at, "expected \"model.key\" or {\"model\", \"key\", \"format\"}");
    }
    for (const auto& [key, value] : v.items()) {
        std::string* field = key == "model" ? &out.model : key == "key" ? &out.key : key == "format" ? &out.format : nullptr;
        if (field == nullptr) {
            return ctx.fail(at + "/" + key, "unknown key (model, key, format)");
        }
        if (!readString(ctx, value, at + "/" + key, *field)) {
            return false;
        }
    }
    if (out.model.empty() || (out.key.empty() && what != EGuiBind::kRows)) {
        return ctx.fail(at, "a binding needs \"model\" and \"key\"");
    }
    return true;
}

bool readNode(Context_t& ctx, const json& v, const std::string& at, ScreenNode_t& node, bool rowTemplate);

bool readNodeKey(Context_t& ctx, const std::string& key, const json& v, const std::string& at, ScreenNode_t& node) {
    auto optionalString = [&](std::optional<std::string>& out) {
        std::string s;
        if (!readString(ctx, v, at, s)) return false;
        out = std::move(s);
        return true;
    };
    auto optionalBool = [&](std::optional<bool>& out) {
        bool b = false;
        if (!readBool(ctx, v, at, b)) return false;
        out = b;
        return true;
    };
    auto optionalCount = [&](std::optional<uint32_t>& out) {
        uint64_t n = 0;
        if (!readUnsigned(ctx, v, at, n)) return false;
        out = static_cast<uint32_t>(n);
        return true;
    };
    if (key == "type") return true;  // read first by readNode
    if (key == "name") return readString(ctx, v, at, node.name);
    if (key == "text") return optionalString(node.text);
    if (key == "placeholder") return optionalString(node.placeholder);
    if (key == "tab") return optionalString(node.tab);
    if (key == "checked") return optionalBool(node.checked);
    if (key == "password") return optionalBool(node.password);
    if (key == "visible") return optionalBool(node.visible);
    if (key == "enabled") return optionalBool(node.enabled);
    if (key == "focusable") return optionalBool(node.focusable);
    if (key == "hitTestable") return optionalBool(node.hitTestable);
    if (key == "notify") return optionalBool(node.notify);
    if (key == "wrap") return optionalBool(node.wrap);
    if (key == "group") return optionalCount(node.group);
    if (key == "columns") return optionalCount(node.columns);
    if (key == "maxLength") return optionalCount(node.maxLength);
    if (key == "items") return readStrings(ctx, v, at, node.items);
    if (key == "accept") return readStrings(ctx, v, at, node.accept);
    if (key == "style") return readStyle(ctx, v, at, node.styles);
    if (key == "value" || key == "rowHeight") {
        float x = 0.0f;
        if (!readFloat(ctx, v, at, x)) return false;
        (key == "value" ? node.value : node.rowHeight) = x;
        return true;
    }
    if (key == "selected") {
        if (!v.is_number_integer()) return ctx.fail(at, "expected a whole number");
        node.selected = v.get<int64_t>();
        return true;
    }
    if (key == "userData") {
        uint64_t n = 0;
        if (!readUnsigned(ctx, v, at, n)) return false;
        node.userData = n;
        return true;
    }
    if (key == "classes") {
        if (v.is_string()) {  // "a b c"
            const std::string& s = v.get_ref<const std::string&>();
            for (std::size_t start = 0; start < s.size();) {
                const std::size_t end = std::min(s.find(' ', start), s.size());
                if (end > start) node.classes.push_back(s.substr(start, end - start));
                start = end + 1;
            }
            return true;
        }
        return readStrings(ctx, v, at, node.classes);
    }
    if (key == "range") {
        if (!numbers(v, 2) && !numbers(v, 3)) {
            return ctx.fail(at, "expected [min, max] or [min, max, step]");
        }
        node.range = glm::vec3{v[0].get<float>(), v[1].get<float>(), v.size() == 3 ? v[2].get<float>() : 0.0f};
        return true;
    }
    if (key == "bind") {
        if (!v.is_object()) return ctx.fail(at, "expected {\"text\": \"model.key\", ...}");
        for (const auto& [kind, value] : v.items()) {
            const std::optional<EGuiBind> what = lookup(kBinds, kind);
            if (!what) {
                return ctx.fail(at + "/" + kind, "unknown binding (text, value, checked, selected, visible, enabled, background, "
                                                 "textColor, borderColor, opacity, rows)");
            }
            ScreenBind_t bind;
            if (!readBind(ctx, *what, value, at + "/" + kind, bind)) return false;
            node.binds.push_back(std::move(bind));
        }
        return true;
    }
    if (key == "drag") {
        if (!v.is_object() || !v.contains("type")) return ctx.fail(at, "expected {\"type\": .., \"payload\": ..}");
        for (const auto& [k, value] : v.items()) {
            if (k == "type") {
                if (!readString(ctx, value, at + "/type", node.dragType)) return false;
            } else if (k == "payload") {
                if (!readUnsigned(ctx, value, at + "/payload", node.dragPayload)) return false;
            } else {
                return ctx.fail(at + "/" + k, "unknown key (type, payload)");
            }
        }
        return true;
    }
    if (key == "neighbors") {
        if (!v.is_object()) return ctx.fail(at, "expected {\"up\": \"name\", ...}");
        for (const auto& [k, value] : v.items()) {
            const auto found = std::ranges::find(kNavNames, k);
            if (found == kNavNames.end()) return ctx.fail(at + "/" + k, "unknown direction (up, down, left, right)");
            if (!readString(ctx, value, at + "/" + k, node.neighbors[static_cast<std::size_t>(found - kNavNames.begin())])) return false;
        }
        return true;
    }
    if (key == "row") {
        if (node.type != EWidget::kList) return ctx.fail(at, "only a list has a row template");
        node.row = std::make_unique<ScreenNode_t>();
        return readNode(ctx, v, at, *node.row, true);
    }
    if (key == "children") {
        if (!v.is_array()) return ctx.fail(at, "expected an array of widgets");
        for (std::size_t i = 0; i < v.size(); ++i) {
            ScreenNode_t child;
            if (!readNode(ctx, v[i], at + "/" + std::to_string(i), child, false)) return false;
            if (node.type == EWidget::kTabs && (child.type != EWidget::kPanel || !child.tab.has_value())) {
                return ctx.fail(at + "/" + std::to_string(i), "a page of tabs is a panel with \"tab\": \"label\"");
            }
            node.children.push_back(std::move(child));
        }
        return true;
    }
    return ctx.fail(at, "unknown key");
}

bool readNode(Context_t& ctx, const json& v, const std::string& at, ScreenNode_t& node, bool rowTemplate) {
    if (!v.is_object()) {
        return ctx.fail(at, "expected a widget object");
    }
    if (v.contains("type")) {
        const json& type = v["type"];
        const std::optional<EWidget> t = type.is_string() ? typeFromName(type.get_ref<const std::string&>()) : std::nullopt;
        if (!t || (rowTemplate && *t != EWidget::kPanel)) {
            return ctx.fail(at + "/type", rowTemplate ? "a row template is a panel" : "unknown widget type");
        }
        node.type = *t;
    } else if (!rowTemplate) {
        return ctx.fail(at, "a widget needs \"type\"");
    }
    for (const auto& [key, value] : v.items()) {
        if (!readNodeKey(ctx, key, value, at + "/" + key, node)) {
            return false;
        }
    }
    return true;
}

bool readThemeValues(Context_t& ctx, const json& v, const std::string& at, std::vector<std::pair<std::string, uint32_t>>* colors,
                     std::vector<std::pair<std::string, float>>* sizes) {
    if (!v.is_object()) {
        return ctx.fail(at, "expected an object of name: value");
    }
    for (const auto& [name, value] : v.items()) {
        if (colors != nullptr) {
            const std::optional<uint32_t> rgba = colorOf(value);
            if (!rgba) return ctx.fail(at + "/" + name, "expected a colour: \"#rrggbb\", \"#rrggbbaa\" or [r, g, b, a]");
            colors->emplace_back(name, *rgba);
        } else {
            float dp = 0.0f;
            if (!readFloat(ctx, value, at + "/" + name, dp)) return false;
            sizes->emplace_back(name, dp);
        }
    }
    return true;
}

// The style sheet part of a file. screen: "styles" and "root" belong to the screen and are skipped here.
bool readSheet(Context_t& ctx, const json& file, SheetDoc_t& sheet, bool screen) {
    for (const auto& [key, value] : file.items()) {
        const std::string at = "/" + key;
        if (screen && (key == "styles" || key == "root")) {
            continue;
        }
        if (key == "colors") {
            if (!readThemeValues(ctx, value, at, &sheet.colors, nullptr)) return false;
        } else if (key == "sizes") {
            if (!readThemeValues(ctx, value, at, nullptr, &sheet.sizes)) return false;
        } else if (key == "theme") {
            if (!readString(ctx, value, at, sheet.theme)) return false;
        } else if (key == "themes") {
            if (!value.is_object()) return ctx.fail(at, "expected {\"name\": {\"colors\": .., \"sizes\": ..}}");
            for (const auto& [name, theme] : value.items()) {
                Theme_t& t = sheet.themes.emplace_back(Theme_t{.name = name});
                if (!theme.is_object()) return ctx.fail(at + "/" + name, "expected {\"colors\": .., \"sizes\": ..}");
                for (const auto& [part, values] : theme.items()) {
                    const std::string where = at + "/" + name + "/" + part;
                    if (part == "colors") {
                        if (!readThemeValues(ctx, values, where, &t.colors, nullptr)) return false;
                    } else if (part == "sizes") {
                        if (!readThemeValues(ctx, values, where, nullptr, &t.sizes)) return false;
                    } else {
                        return ctx.fail(where, "unknown key (colors, sizes)");
                    }
                }
            }
        } else if (key == "classes") {
            if (!value.is_object()) return ctx.fail(at, "expected {\"class\": {style}}");
            for (const auto& [name, style] : value.items()) {
                SheetClass_t& c = sheet.classes.emplace_back(SheetClass_t{.name = name});
                if (!readStyle(ctx, style, at + "/" + name, c.styles)) return false;
            }
        } else if (key == "animations") {
            if (!value.is_object()) return ctx.fail(at, "expected {\"name\": [keyframes]}");
            for (const auto& [name, keys] : value.items()) {
                const std::string where = at + "/" + name;
                if (!keys.is_array() || keys.empty()) return ctx.fail(where, "expected an array of keyframes");
                SheetAnimation_t& a = sheet.animations.emplace_back(SheetAnimation_t{.name = name});
                for (std::size_t i = 0; i < keys.size(); ++i) {
                    const std::string w = where + "/" + std::to_string(i);
                    if (!keys[i].is_object() || !keys[i].contains("time")) return ctx.fail(w, "a keyframe needs \"time\" (0..1)");
                    GuiKeyframe_t& k = a.keys.emplace_back();
                    for (const auto& [prop, x] : keys[i].items()) {
                        if (prop == "time") {
                            if (!readFloat(ctx, x, w + "/time", k.time)) return false;
                        } else if (!readProperty(ctx, prop, x, w + "/" + prop, k.style)) {
                            return false;
                        }
                    }
                }
            }
        } else {
            return ctx.fail(at, screen ? "unknown key (styles, root, colors, sizes, themes, theme, classes, animations)"
                                       : "unknown key (colors, sizes, themes, theme, classes, animations)");
        }
    }
    return true;
}

// Text -> JSON; syntax errors carry nlohmann's line and column.
std::optional<json> readJson(const std::string& path, std::string& error) {
    const TextResult_t text = files::readText(path);
    if (!text) {
        error = path + ": " + text.error();
        return std::nullopt;
    }
    try {
        json value = json::parse(*text, nullptr, true, true);  // comments allowed
        if (!value.is_object()) {
            error = path + ": the file must hold a JSON object";
            return std::nullopt;
        }
        return value;
    } catch (const json::exception& e) {
        error = path + ": " + e.what();
        return std::nullopt;
    }
}

// The job: the main file, then the style sheets it names. Pure data in, pure data out.
void readAndParse(LoadResult_t& result, const std::string& path, bool sheetOnly) {
    result.doc = std::make_shared<ScreenDoc_t>();
    result.files.push_back(path);
    std::optional<json> main = readJson(path, result.error);
    if (!main) {
        return;
    }
    Context_t ctx{.doc = *result.doc, .file = path};
    std::vector<std::string> sheets;
    if (!sheetOnly && main->contains("styles")) {
        if (!readStrings(ctx, (*main)["styles"], "/styles", sheets)) {
            result.error = ctx.error;
            return;
        }
    }
    for (const std::string& sheet : sheets) {
        if (!files::isSafePath(sheet)) {
            result.error = path + ": /styles: not a safe relative path: " + sheet;
            return;
        }
        result.files.push_back(sheet);
    }
    for (const std::string& sheet : sheets) {
        std::optional<json> file = readJson(sheet, result.error);
        if (!file) {
            return;
        }
        Context_t sheetCtx{.doc = *result.doc, .file = sheet};
        if (!readSheet(sheetCtx, *file, result.doc->sheets.emplace_back(), false)) {
            result.error = sheetCtx.error;
            return;
        }
    }
    if (!readSheet(ctx, *main, result.doc->sheets.emplace_back(), !sheetOnly)) {
        result.error = ctx.error;
        return;
    }
    if (sheetOnly) {
        return;
    }
    if (!main->contains("root")) {
        result.error = path + ": /: a screen needs \"root\"";
        return;
    }
    if (!readNode(ctx, (*main)["root"], "/root", result.doc->root.emplace(), false)) {
        result.error = ctx.error;
    }
}

void collectClasses(const ScreenNode_t& node, std::vector<std::string_view>& out) {
    for (const std::string& c : node.classes) {
        out.push_back(c);
    }
    if (node.row != nullptr) {
        collectClasses(*node.row, out);
    }
    for (const ScreenNode_t& child : node.children) {
        collectClasses(child, out);
    }
}

struct PendingNeighbor_t {
    uint32_t widget = kNone;
    EGuiNav direction = EGuiNav::kUp;
    std::string name;
};

}  // namespace

// ---------------------------------------------------------------------------
// Requests
// ---------------------------------------------------------------------------
uint32_t CGui::loadScreen(std::string_view path, WidgetId_t parent) {
    return m_initialized ? m_files.loadScreen(*this, path, parent) : 0;
}

uint32_t CGui::loadStyleSheet(std::string_view path) { return m_initialized ? m_files.loadStyleSheet(path) : 0; }

WidgetId_t CGui::screenWidget(uint32_t request) const { return m_files.screenWidget(request); }

void CGui::unloadScreen(uint32_t request) { m_files.unload(*this, request); }

uint32_t CGuiFiles::loadScreen(const CGui& gui, std::string_view path, WidgetId_t parent) {
    if (!files::isSafePath(path) || gui.resolve(parent) == kNone) {
        return 0;
    }
    Request_t& r = m_requests.emplace_back(Request_t{.id = m_nextRequest++, .path = std::string{path}, .parent = parent});
    startLoad(r);
    return r.id;
}

uint32_t CGuiFiles::loadStyleSheet(std::string_view path) {
    if (!files::isSafePath(path)) {
        return 0;
    }
    Request_t& r = m_requests.emplace_back(Request_t{.id = m_nextRequest++, .path = std::string{path}, .sheetOnly = true});
    startLoad(r);
    return r.id;
}

WidgetId_t CGuiFiles::screenWidget(uint32_t request) const {
    const auto found = std::ranges::find(m_requests, request, &Request_t::id);
    return found == m_requests.end() ? WidgetId_t{} : found->top;
}

void CGuiFiles::unload(CGui& gui, uint32_t request) {
    const auto found = std::ranges::find(m_requests, request, &Request_t::id);
    if (found == m_requests.end()) {
        return;
    }
    gui.destroy(found->top);
    if (IFiles* fileSystem = files::get()) {
        for (WatchId_t watch : found->watches) {
            fileSystem->unwatch(watch);
        }
    }
    m_requests.erase(found);  // a job still running finds no request and is dropped
}

void CGuiFiles::clear() {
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
}

// The job touches only its result; `this` is used on the main thread (the module's one CGui outlives every job).
void CGuiFiles::startLoad(Request_t& request) {
    auto result = std::make_shared<LoadResult_t>();
    result->request = request.id;
    result->ticket = ++request.ticket;
    result->epoch = m_epoch;
    threading::runThen([result, path = request.path, sheetOnly = request.sheetOnly] { readAndParse(*result, path, sheetOnly); },
                       [this, result] {
                           if (result->epoch == m_epoch) {
                               m_loaded.push_back(result);  // applied in the next update()
                           }
                       });
}

void CGuiFiles::pump(CGui& gui) {
    if (!m_loaded.empty()) {
        const std::vector<std::shared_ptr<LoadResult_t>> loaded = std::move(m_loaded);
        m_loaded.clear();
        for (const std::shared_ptr<LoadResult_t>& result : loaded) {
            applyLoad(gui, result);
        }
    }
    IFiles* fileSystem = files::get();
    if (fileSystem == nullptr) {
        return;
    }
    for (Request_t& r : m_requests) {
        bool changed = false;
        for (WatchId_t watch : r.watches) {
            while (fileSystem->nextChange(watch)) {
                changed = true;
            }
        }
        if (changed && m_hotReload) {
            ZIGZAG_LOG_INFO("gui", "reloading {}", r.path);
            startLoad(r);
        }
    }
}

// ---------------------------------------------------------------------------
// Applying a load: validate, style sheets, then the tree
// ---------------------------------------------------------------------------
namespace {

// Everything from a node except its children (they are built by the caller).
void applyNode(CGui& gui, uint32_t widget, const ScreenNode_t& n, const std::shared_ptr<const void>& owner,
               std::vector<PendingNeighbor_t>* neighbors) {
    const WidgetId_t id = gui.idOf(widget);
    if (!n.name.empty()) gui.setName(id, n.name);
    for (const std::string& c : n.classes) static_cast<void>(gui.addClass(id, c));
    for (std::size_t s = 0; s < kGuiStateCount; ++s) {
        if (n.styles[s].has_value()) gui.setStyle(id, *n.styles[s], static_cast<EGuiState>(s));
    }
    if (n.range) gui.setRange(id, n.range->x, n.range->y, n.range->z);
    if (n.value) gui.setValue(id, *n.value);
    if (!n.items.empty()) {
        std::vector<std::string_view> items(n.items.begin(), n.items.end());
        gui.setItems(id, items);
    }
    if (n.selected) gui.setSelected(id, *n.selected);
    if (n.group) gui.setGroup(id, *n.group);
    if (n.checked) gui.setChecked(id, *n.checked);
    if (n.columns) gui.setGridColumns(id, *n.columns);
    if (n.maxLength) gui.setMaxLength(id, *n.maxLength);
    if (n.password) gui.setPassword(id, *n.password);
    if (n.placeholder) gui.setPlaceholder(id, *n.placeholder);
    if (n.text) gui.setText(id, *n.text);
    if (n.visible) gui.setVisible(id, *n.visible);
    if (n.enabled) gui.setEnabled(id, *n.enabled);
    if (n.focusable) gui.setFocusable(id, *n.focusable);
    if (n.hitTestable) gui.setHitTestable(id, *n.hitTestable);
    if (n.notify) gui.setNotify(id, *n.notify);
    if (n.wrap) gui.setNavWrap(id, *n.wrap);
    if (n.userData) gui.setUserData(id, *n.userData);
    if (!n.dragType.empty()) gui.setDragSource(id, n.dragType, n.dragPayload);
    if (!n.accept.empty()) {
        std::vector<std::string_view> types(n.accept.begin(), n.accept.end());
        gui.setDropTypes(id, types);
    }
    if (n.type == EWidget::kList) {
        if (n.rowHeight) gui.setListRows(id, 0, *n.rowHeight);
        if (n.row != nullptr) gui.extra(widget).rowTemplate = std::shared_ptr<const ScreenNode_t>(owner, n.row.get());
    }
    for (const ScreenBind_t& b : n.binds) static_cast<void>(gui.bind(id, b.what, b.model, b.key, b.format));
    if (neighbors != nullptr) {
        for (std::size_t d = 0; d < n.neighbors.size(); ++d) {
            if (!n.neighbors[d].empty()) {
                neighbors->push_back(PendingNeighbor_t{.widget = widget, .direction = static_cast<EGuiNav>(d), .name = n.neighbors[d]});
            }
        }
    }
}

uint32_t buildNode(CGui& gui, const ScreenNode_t& n, uint32_t parent, const std::shared_ptr<const void>& owner,
                   std::vector<PendingNeighbor_t>* neighbors) {
    uint32_t widget = kNone;
    if (gui.at(parent).type == EWidget::kTabs) {
        widget = gui.resolve(gui.addTab(gui.idOf(parent), n.tab.value_or("")));  // the page panel
    } else {
        widget = gui.createWidget(n.type, parent);
    }
    applyNode(gui, widget, n, owner, neighbors);
    for (const ScreenNode_t& child : n.children) {
        static_cast<void>(buildNode(gui, child, widget, owner, neighbors));
    }
    return widget;
}

}  // namespace

void CGui::buildRow(uint32_t row, const ScreenNode_t& node) {
    // The template's owner is the row template pointer of the list (it keeps the file alive).
    const uint32_t list = m_widgets[row].parent;
    const std::shared_ptr<const void> owner = m_extras[m_widgets[list].extra].rowTemplate;
    applyNode(*this, row, node, owner, nullptr);
    for (const ScreenNode_t& child : node.children) {
        static_cast<void>(buildNode(*this, child, row, owner, nullptr));
    }
}

void CGuiFiles::applyLoad(CGui& gui, const std::shared_ptr<LoadResult_t>& result) {
    const auto found = std::ranges::find(m_requests, result->request, &Request_t::id);
    if (found == m_requests.end() || found->ticket != result->ticket) {
        return;  // unloaded, or a newer load is on its way
    }
    Request_t& r = *found;
    const uint32_t id = r.id;
    auto failed = [&gui, id](const std::string& error) {
        ZIGZAG_LOG_WARN("gui", "{}", error);
        gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kScreenFailed, .index = id, .text = error});
    };
    // Watch what was read (a file that failed to parse keeps its watches, so fixing it reloads).
    if (IFiles* fileSystem = files::get(); fileSystem != nullptr && (result->error.empty() || r.watches.empty()) &&
                                             r.files != result->files) {
        for (WatchId_t watch : r.watches) {
            fileSystem->unwatch(watch);
        }
        r.watches.clear();
        for (const std::string& file : result->files) {
            if (const WatchId_t watch = fileSystem->watch(file); watch != 0) {
                r.watches.push_back(watch);
            }
        }
        r.files = result->files;
    }
    if (!result->error.empty()) {
        failed(result->error);
        return;
    }
    const ScreenDoc_t& doc = *result->doc;

    // Validate before changing anything: classes and themes must exist (here or in the files).
    std::vector<std::string_view> used;
    if (doc.root) {
        collectClasses(*doc.root, used);
    }
    auto definedInFiles = [&doc](std::string_view name) {
        return std::ranges::any_of(doc.sheets, [name](const SheetDoc_t& s) {
            return std::ranges::any_of(s.classes, [name](const SheetClass_t& c) { return c.name == name; });
        });
    };
    for (std::string_view name : used) {
        if (!gui.classExists(name) && !definedInFiles(name)) {
            failed(std::format("{}: unknown class \"{}\"", r.path, name));
            return;
        }
    }
    for (const SheetDoc_t& s : doc.sheets) {
        const bool known = s.theme.empty() || gui.themeExists(s.theme) ||
                           std::ranges::any_of(doc.sheets, [&s](const SheetDoc_t& o) {
                               return std::ranges::any_of(o.themes, [&s](const Theme_t& t) { return t.name == s.theme; });
                           });
        if (!known) {
            failed(std::format("{}: unknown theme \"{}\"", r.path, s.theme));
            return;
        }
    }
    const uint32_t parent = r.sheetOnly ? kNone : gui.resolve(r.parent);
    if (!r.sheetOnly && parent == kNone) {
        failed(r.path + ": the parent widget is gone");
        return;
    }

    // Style sheets. A reload defines its classes anew (a removed property goes away).
    const bool reload = r.loaded;
    if (reload) {
        for (const SheetDoc_t& s : doc.sheets) {
            for (const SheetClass_t& c : s.classes) {
                gui.resetClass(c.name);
            }
        }
    }
    for (const SheetDoc_t& s : doc.sheets) {
        for (const Theme_t& t : s.themes) {
            for (const auto& [name, rgba] : t.colors) gui.defineThemeColor(t.name, name, rgba);
            for (const auto& [name, dp] : t.sizes) gui.defineThemeSize(t.name, name, dp);
        }
        for (const auto& [name, rgba] : s.colors) gui.setThemeColor(name, rgba);
        for (const auto& [name, dp] : s.sizes) gui.setThemeSize(name, dp);
        for (const SheetClass_t& c : s.classes) {
            for (std::size_t state = 0; state < kGuiStateCount; ++state) {
                if (c.styles[state].has_value()) {
                    gui.defineClass(c.name, *c.styles[state], static_cast<EGuiState>(state));
                }
            }
        }
        for (const SheetAnimation_t& a : s.animations) {
            gui.defineAnimation(a.name, a.keys);
        }
        if (!s.theme.empty()) {
            static_cast<void>(gui.setTheme(s.theme));
        }
    }

    // The tree: built new; on a reload it takes the old one's place among its siblings.
    if (doc.root) {
        uint32_t order = kNone;
        if (const uint32_t old = gui.resolve(r.top); old != kNone) {
            order = 0;
            for (uint32_t s = gui.at(old).prev; s != kNone; s = gui.at(s).prev) {
                ++order;
            }
            gui.destroyWidget(old);
        }
        std::vector<PendingNeighbor_t> neighbors;
        const std::shared_ptr<const void> owner = result->doc;
        const uint32_t top = buildNode(gui, *doc.root, parent, owner, &neighbors);
        r.top = gui.idOf(top);
        if (order != kNone) {
            gui.setOrder(r.top, order);
        }
        for (const PendingNeighbor_t& n : neighbors) {
            const WidgetId_t other = gui.find(n.name, r.top);
            if (!other.valid()) {
                ZIGZAG_LOG_WARN("gui", "{}: neighbor \"{}\" not found", r.path, n.name);
            }
            gui.setNeighbor(gui.idOf(n.widget), n.direction, other);
        }
    }
    r.loaded = true;
    gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kScreenLoaded, .widget = r.top, .index = id, .created = !reload});
}

// ---------------------------------------------------------------------------
// Inspector
// ---------------------------------------------------------------------------
namespace {

[[nodiscard]] std::string lengthText(const GuiLength_t& l) {
    switch (l.unit) {
        case EGuiUnit::kAuto: return "auto";
        case EGuiUnit::kPercent: return std::format("{}%", l.value);
        case EGuiUnit::kDp: return std::format("{}", l.value);
        case EGuiUnit::kUndefined: break;
    }
    return "-";
}

[[nodiscard]] std::string colorText(uint32_t c) {
    return std::format("#{:02x}{:02x}{:02x}{:02x}", c & 0xFFu, (c >> 8) & 0xFFu, (c >> 16) & 0xFFu, c >> 24);
}

}  // namespace

std::string CGui::describe(WidgetId_t widget) const {
    const uint32_t i = resolve(widget);
    if (i == kNone) {
        return {};
    }
    const Widget_t& w = m_widgets[i];
    std::string out = std::format("type: {}\nname: {}\nclasses:", typeName(w.type), w.name);
    for (uint8_t c = 0; c < w.classCount; ++c) {
        out += " " + m_classes[w.classes[c]].name;
    }
    out += "\nstate:";
    bool any = false;
    for (const Name_t<EGuiState>& s : kStates) {
        if ((w.states & stateBit(s.value)) != 0) {
            out += " " + std::string{s.name.substr(1)};
            any = true;
        }
    }
    out += any ? "" : " normal";
    out += (w.flags & kFlagVisible) == 0 ? " hidden" : "";
    out += std::format("\nrect: {} {} {} {}\n", w.rect.x, w.rect.y, w.rect.width, w.rect.height);
    if (!w.text.empty()) {
        out += std::format("text: {}\n", w.text);
    }
    out += "style:\n";
    const GuiStyle_t s = publish(w.resolved);
    for (const auto& f : kLengthFields) {
        if ((s.*f.member).has_value()) out += std::format("  {}: {}\n", f.name, lengthText(*(s.*f.member)));
    }
    for (const auto& f : kEdgeFields) {
        if (const auto& e = s.*f.member; e.has_value()) {
            out += std::format("  {}: {} {} {} {}\n", f.name, lengthText(e->left), lengthText(e->top), lengthText(e->right),
                               lengthText(e->bottom));
        }
    }
    for (const auto& f : kColorFields) {
        if ((s.*f.member).has_value()) out += std::format("  {}: {}\n", f.name, colorText((s.*f.member)->rgba));
    }
    for (const auto& f : kFloatFields) {
        if ((s.*f.member).has_value()) out += std::format("  {}: {}\n", f.name, *(s.*f.member));
    }
    for (const auto& f : kBoolFields) {
        if ((s.*f.member).has_value()) out += std::format("  {}: {}\n", f.name, *(s.*f.member));
    }
    if (s.flexDirection) out += std::format("  flexDirection: {}\n", labelOf(kDirections, *s.flexDirection));
    if (s.flexWrap) out += std::format("  flexWrap: {}\n", labelOf(kWraps, *s.flexWrap));
    if (s.justify) out += std::format("  justify: {}\n", labelOf(kJustifies, *s.justify));
    if (s.alignItems) out += std::format("  alignItems: {}\n", labelOf(kAligns, *s.alignItems));
    if (s.alignSelf) out += std::format("  alignSelf: {}\n", labelOf(kAligns, *s.alignSelf));
    if (s.position) out += std::format("  position: {}\n", labelOf(kPositions, *s.position));
    if (s.textAlign) out += std::format("  textAlign: {}\n", labelOf(kTextAligns, *s.textAlign));
    if (s.fontFamily && !s.fontFamily->empty()) out += std::format("  fontFamily: {}\n", *s.fontFamily);
    if (s.transform) {
        out += std::format("  transform: translate {} {} scale {} {} rotate {}\n", s.transform->translate.x, s.transform->translate.y,
                           s.transform->scale.x, s.transform->scale.y, s.transform->rotate);
    }
    for (const GuiTransition_t& t : s.transitions) {
        out += std::format("  transition: {} {}s\n", propertyName(t.property), t.duration);
    }
    return out;
}

}  // namespace zigzag::gui
