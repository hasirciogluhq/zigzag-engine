#include "engine/gui/gui.hpp"

#include <algorithm>
#include <cmath>

// gui.dll: transitions (a resolved value that changes moves to its new value over time) and keyframe animations.
// Both are layers on top of a widget's resolved style, applied when the widget is resolved (resolveStyles); update()
// advances them and marks only the animating widgets for resolving again.
namespace zigzag::gui {
namespace {

constexpr std::array<std::string_view, kGuiPropertyCount> kPropertyNames{
    "opacity", "background", "borderColor", "textColor", "imageTint", "width", "height", "minWidth", "minHeight",
    "maxWidth", "maxHeight", "borderWidth", "cornerRadius", "fontSize", "gap", "margin", "padding", "inset", "transform"};

[[nodiscard]] uint32_t bitOf(EGuiProperty p) { return 1u << static_cast<uint32_t>(p); }

// The property as numbers. defaults: a missing opacity reads as 1 and a missing transform as none (transitions);
// without: only a property the style sets (keyframes).
bool readProperty(const CGui& gui, const Style_t& s, EGuiProperty p, AnimValue_t& out, bool defaults) {
    out = AnimValue_t{};
    auto color = [&](const std::optional<Col_t>& c) {
        if (!c.has_value()) {
            return false;
        }
        const uint32_t rgba = gui.color(c, 0);
        for (std::size_t i = 0; i < 4; ++i) {
            out.v[i] = static_cast<float>((rgba >> (8 * i)) & 0xFFu);
        }
        return true;
    };
    auto length = [&](const std::optional<Len_t>& l) {
        if (!l.has_value() || (l->unit != EGuiUnit::kDp && l->unit != EGuiUnit::kPercent)) {
            return false;
        }
        out.v[0] = l->unit == EGuiUnit::kDp ? gui.px(*l, 1.0f) : l->value;  // theme sizes become their dp
        out.unit[0] = l->unit;
        return true;
    };
    auto edges = [&](const std::optional<Edges_t>& e) {
        if (!e.has_value()) {
            return false;
        }
        for (std::size_t i = 0; i < 4; ++i) {
            const Len_t& l = e->edge[i];
            out.v[i] = l.unit == EGuiUnit::kDp ? gui.px(l, 1.0f) : l.value;
            out.unit[i] = l.unit;
        }
        return true;
    };
    switch (p) {
        case EGuiProperty::kOpacity:
            if (!s.opacity.has_value() && !defaults) {
                return false;
            }
            out.v[0] = s.opacity.value_or(1.0f);
            return true;
        case EGuiProperty::kBackground: return color(s.background);
        case EGuiProperty::kBorderColor: return color(s.borderColor);
        case EGuiProperty::kTextColor: return color(s.textColor);
        case EGuiProperty::kImageTint: return color(s.imageTint);
        case EGuiProperty::kWidth: return length(s.width);
        case EGuiProperty::kHeight: return length(s.height);
        case EGuiProperty::kMinWidth: return length(s.minWidth);
        case EGuiProperty::kMinHeight: return length(s.minHeight);
        case EGuiProperty::kMaxWidth: return length(s.maxWidth);
        case EGuiProperty::kMaxHeight: return length(s.maxHeight);
        case EGuiProperty::kBorderWidth: return length(s.borderWidth);
        case EGuiProperty::kCornerRadius: return length(s.cornerRadius);
        case EGuiProperty::kFontSize: return length(s.fontSize);
        case EGuiProperty::kGap: return length(s.gap);
        case EGuiProperty::kMargin: return edges(s.margin);
        case EGuiProperty::kPadding: return edges(s.padding);
        case EGuiProperty::kInset: return edges(s.inset);
        case EGuiProperty::kTransform: {
            if (!s.transform.has_value() && !defaults) {
                return false;
            }
            const GuiTransform_t t = s.transform.value_or(GuiTransform_t{});
            out.v = {t.translate.x, t.translate.y, t.scale.x, t.scale.y, t.rotate, 0.0f};
            return true;
        }
    }
    return false;
}

void writeProperty(Style_t& s, EGuiProperty p, const AnimValue_t& value) {
    auto color = [&](std::optional<Col_t>& c) {
        uint32_t rgba = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            rgba |= static_cast<uint32_t>(std::clamp(std::lround(value.v[i]), 0L, 255L)) << (8 * i);
        }
        c = Col_t{.rgba = rgba};
    };
    auto length = [&](std::optional<Len_t>& l) { l = Len_t{.value = value.v[0], .unit = value.unit[0]}; };
    auto edges = [&](std::optional<Edges_t>& e) {
        Edges_t out;
        for (std::size_t i = 0; i < 4; ++i) {
            out.edge[i] = Len_t{.value = value.v[i], .unit = value.unit[i]};
        }
        e = out;
    };
    switch (p) {
        case EGuiProperty::kOpacity: s.opacity = value.v[0]; break;
        case EGuiProperty::kBackground: color(s.background); break;
        case EGuiProperty::kBorderColor: color(s.borderColor); break;
        case EGuiProperty::kTextColor: color(s.textColor); break;
        case EGuiProperty::kImageTint: color(s.imageTint); break;
        case EGuiProperty::kWidth: length(s.width); break;
        case EGuiProperty::kHeight: length(s.height); break;
        case EGuiProperty::kMinWidth: length(s.minWidth); break;
        case EGuiProperty::kMinHeight: length(s.minHeight); break;
        case EGuiProperty::kMaxWidth: length(s.maxWidth); break;
        case EGuiProperty::kMaxHeight: length(s.maxHeight); break;
        case EGuiProperty::kBorderWidth: length(s.borderWidth); break;
        case EGuiProperty::kCornerRadius: length(s.cornerRadius); break;
        case EGuiProperty::kFontSize: length(s.fontSize); break;
        case EGuiProperty::kGap: length(s.gap); break;
        case EGuiProperty::kMargin: edges(s.margin); break;
        case EGuiProperty::kPadding: edges(s.padding); break;
        case EGuiProperty::kInset: edges(s.inset); break;
        case EGuiProperty::kTransform: {
            GuiTransform_t t = s.transform.value_or(GuiTransform_t{});  // keeps the target's origin
            t.translate = {value.v[0], value.v[1]};
            t.scale = {value.v[2], value.v[3]};
            t.rotate = value.v[4];
            s.transform = t;
            break;
        }
    }
}

[[nodiscard]] bool compatible(const AnimValue_t& a, const AnimValue_t& b) { return a.unit == b.unit; }

[[nodiscard]] AnimValue_t lerp(const AnimValue_t& a, const AnimValue_t& b, float t) {
    AnimValue_t out = b;
    for (std::size_t i = 0; i < out.v.size(); ++i) {
        out.v[i] = a.v[i] + (b.v[i] - a.v[i]) * t;
    }
    return out;
}

[[nodiscard]] float trackProgress(const Track_t& t) {
    if (t.finished || t.duration <= 0.0f) {
        return t.finished || t.time >= t.delay ? 1.0f : 0.0f;
    }
    return std::clamp((t.time - t.delay) / t.duration, 0.0f, 1.0f);
}

// Where a playing animation is (0..1, eased); < 0 while it waits for its delay.
[[nodiscard]] float playProgress(const Playing_t& p) {
    const float elapsed = p.time - p.play.delay;
    if (elapsed < 0.0f) {
        return -1.0f;
    }
    const float runs = elapsed / std::max(p.play.duration, 1.0e-4f);  // 0 -> 1 runs done
    float u = 0.0f;
    if (p.play.pingPong) {
        const float m = p.play.loop ? std::fmod(runs, 2.0f) : std::min(runs, 2.0f);
        u = m <= 1.0f ? m : 2.0f - m;
    } else {
        u = p.play.loop ? std::fmod(runs, 1.0f) : std::min(runs, 1.0f);
    }
    return ease(p.play.easing, u);
}

// The value of one property at u between the keyframes that set it.
bool keyframeValue(const CGui& gui, const Animation_t& a, EGuiProperty p, float u, AnimValue_t& out) {
    std::optional<std::size_t> before;
    std::optional<std::size_t> after;
    AnimValue_t value;
    for (std::size_t k = 0; k < a.keys.size(); ++k) {
        if (!readProperty(gui, a.keys[k], p, value, false)) {
            continue;
        }
        if (a.times[k] <= u) {
            before = k;
        }
        if (a.times[k] >= u && !after.has_value()) {
            after = k;
        }
    }
    if (!before.has_value() && !after.has_value()) {
        return false;
    }
    const std::size_t from = before.value_or(*after);
    const std::size_t to = after.value_or(*before);
    AnimValue_t a0;
    AnimValue_t a1;
    static_cast<void>(readProperty(gui, a.keys[from], p, a0, false));
    static_cast<void>(readProperty(gui, a.keys[to], p, a1, false));
    const float span = a.times[to] - a.times[from];
    if (from == to || span <= 0.0f || !compatible(a0, a1)) {
        out = a0;
        return true;
    }
    out = lerp(a0, a1, (u - a.times[from]) / span);
    return true;
}

}  // namespace

std::string_view propertyName(EGuiProperty property) {
    const auto i = static_cast<std::size_t>(property);
    return i < kPropertyNames.size() ? kPropertyNames[i] : std::string_view{"?"};
}

std::optional<EGuiProperty> propertyFromName(std::string_view name) {
    for (std::size_t i = 0; i < kPropertyNames.size(); ++i) {
        if (kPropertyNames[i] == name) {
            return static_cast<EGuiProperty>(i);
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Keyframe animations
// ---------------------------------------------------------------------------
void CGui::defineAnimation(std::string_view name, std::span<const GuiKeyframe_t> keys) {
    if (m_initialized) {
        m_animations.define(*this, name, keys);
    }
}

bool CGui::playAnimation(WidgetId_t widget, std::string_view name, const GuiPlay_t& play) {
    return m_animations.play(*this, widget, name, play);
}

void CGui::stopAnimation(WidgetId_t widget, std::string_view name) { m_animations.stop(*this, widget, name); }

bool CGui::animating(WidgetId_t widget) const { return m_animations.animating(*this, widget); }

void CGuiAnimations::define(CGui& gui, std::string_view name, std::span<const GuiKeyframe_t> keys) {
    if (name.empty()) {
        return;
    }
    Animation_t a{.name = std::string{name}};
    std::vector<std::size_t> order(keys.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::ranges::stable_sort(order, [&keys](std::size_t x, std::size_t y) { return keys[x].time < keys[y].time; });
    AnimValue_t value;
    for (std::size_t i : order) {
        a.times.push_back(std::clamp(keys[i].time, 0.0f, 1.0f));
        a.keys.push_back(gui.intern(keys[i].style));
        for (std::size_t p = 0; p < kGuiPropertyCount; ++p) {
            if (readProperty(gui,a.keys.back(), static_cast<EGuiProperty>(p), value, false)) {
                a.properties |= 1u << p;
            }
        }
    }
    const auto found = std::ranges::find(m_animations, a.name, &Animation_t::name);
    if (found != m_animations.end()) {
        *found = std::move(a);  // widgets playing it go on with the new keys
    } else {
        m_animations.push_back(std::move(a));
    }
}

bool CGuiAnimations::play(CGui& gui, WidgetId_t widget, std::string_view name, const GuiPlay_t& play) {
    const uint32_t i = gui.resolve(widget);
    const auto found = std::ranges::find(m_animations, name, &Animation_t::name);
    if (i == kNone || found == m_animations.end()) {
        return false;
    }
    const auto animation = static_cast<uint32_t>(found - m_animations.begin());
    std::erase_if(m_playing, [i, animation](const Playing_t& p) { return p.widget == i && p.animation == animation; });
    m_playing.push_back(Playing_t{.widget = i, .animation = animation, .play = play});
    gui.at(i).flags |= kFlagAnimated;
    gui.markStyle(i);
    return true;
}

void CGuiAnimations::stop(CGui& gui, WidgetId_t widget, std::string_view name) {
    const uint32_t i = gui.resolve(widget);
    if (i == kNone || (gui.at(i).flags & kFlagAnimated) == 0) {
        return;
    }
    if (name.empty()) {
        forget(i);
    } else {
        std::erase_if(m_playing, [this, i, name](const Playing_t& p) {
            return p.widget == i && m_animations[p.animation].name == name;
        });
    }
    gui.markStyle(i);
}

bool CGuiAnimations::animating(const CGui& gui, WidgetId_t widget) const {
    const uint32_t i = gui.resolve(widget);
    if (i == kNone || (gui.at(i).flags & kFlagAnimated) == 0) {
        return false;
    }
    return std::ranges::any_of(m_tracks, [i](const Track_t& t) { return t.widget == i; }) ||
           std::ranges::any_of(m_playing, [i](const Playing_t& p) { return p.widget == i; });
}

void CGuiAnimations::forget(uint32_t widget) {
    std::erase_if(m_tracks, [widget](const Track_t& t) { return t.widget == widget; });
    std::erase_if(m_playing, [widget](const Playing_t& p) { return p.widget == widget; });
}

void CGuiAnimations::clear() {
    m_transitionSets.clear();
    m_tracks.clear();
    m_animations.clear();
    m_playing.clear();
}

uint32_t CGuiAnimations::addTransitions(std::span<const GuiTransition_t> transitions) {
    m_transitionSets.emplace_back(transitions.begin(), transitions.end());
    return static_cast<uint32_t>(m_transitionSets.size());
}

std::span<const GuiTransition_t> CGuiAnimations::transitions(uint32_t set) const {
    if (set == 0 || set > m_transitionSets.size()) {
        return {};
    }
    return m_transitionSets[set - 1];
}

// ---------------------------------------------------------------------------
// Per frame
// ---------------------------------------------------------------------------
void CGuiAnimations::advance(CGui& gui, float dt) {
    for (Track_t& t : m_tracks) {
        if (t.finished) {
            continue;
        }
        t.time += dt;
        if (t.time >= t.delay + t.duration) {
            t.finished = true;  // shows exactly `to` in this frame's resolve, then dropFinishedTracks removes it
        }
        gui.markStyle(t.widget);
    }
    for (std::size_t n = 0; n < m_playing.size();) {
        Playing_t& p = m_playing[n];
        p.time += dt;
        gui.markStyle(p.widget);
        const float total = p.play.delay + p.play.duration * (p.play.pingPong ? 2.0f : 1.0f);
        if (!p.play.loop && p.time >= total) {
            const uint32_t widget = p.widget;
            const std::string name = m_animations[p.animation].name;
            m_playing.erase(m_playing.begin() + static_cast<std::ptrdiff_t>(n));
            gui.pushEvent(GuiEvent_t{.type = EGuiEvent::kAnimationEnd, .text = name}, widget);
            continue;
        }
        ++n;
    }
}

void CGuiAnimations::dropFinishedTracks() {
    std::erase_if(m_tracks, [](const Track_t& t) { return t.finished; });
}

// The layers on top of a resolved style: running transitions, then playing keyframe animations. A transition starts
// when a listed property's value differs from what was shown (`old`), unless a keyframe animation drives it.
void CGuiAnimations::apply(CGui& gui, uint32_t widget,const Style_t& old, Style_t& s) {
    uint32_t keyed = 0;
    for (const Playing_t& p : m_playing) {
        if (p.widget == widget) {
            keyed |= m_animations[p.animation].properties;
        }
    }
    const std::vector<GuiTransition_t>* listed = s.transitions != 0 ? &m_transitionSets[s.transitions - 1] : nullptr;
    const auto isListed = [listed](EGuiProperty p) {
        return listed != nullptr && std::ranges::any_of(*listed, [p](const GuiTransition_t& t) { return t.property == p; });
    };
    std::erase_if(m_tracks, [widget, &isListed](const Track_t& t) { return t.widget == widget && !isListed(t.property); });

    const bool shownBefore = (gui.at(widget).flags & kFlagResolved) != 0;
    if (listed != nullptr) {
        for (const GuiTransition_t& transition : *listed) {
            if ((keyed & bitOf(transition.property)) != 0) {
                continue;
            }
            AnimValue_t from;
            AnimValue_t to;
            const bool hasOld = shownBefore && readProperty(gui, old, transition.property, from, true);
            const bool hasNew = readProperty(gui,s, transition.property, to, true);
            const auto track = std::ranges::find_if(m_tracks, [widget, &transition](const Track_t& t) {
                return t.widget == widget && t.property == transition.property;
            });
            if (track != m_tracks.end() && hasNew && track->to == to) {
                continue;  // already on its way there
            }
            if (!hasOld || !hasNew || !compatible(from, to) || from == to) {
                if (track != m_tracks.end()) {
                    m_tracks.erase(track);
                }
                continue;
            }
            const Track_t moving{.widget = widget,
                                 .property = transition.property,
                                 .from = from,
                                 .to = to,
                                 .delay = std::max(0.0f, transition.delay),
                                 .duration = std::max(0.0f, transition.duration),
                                 .easing = transition.easing};
            if (track != m_tracks.end()) {
                *track = moving;  // retargeted mid-way: starts from what is shown now
            } else {
                m_tracks.push_back(moving);
            }
        }
    }

    bool any = false;
    for (const Track_t& t : m_tracks) {
        if (t.widget == widget) {
            any = true;
            writeProperty(s, t.property, t.finished ? t.to : lerp(t.from, t.to, ease(t.easing, trackProgress(t))));
        }
    }
    for (const Playing_t& p : m_playing) {
        if (p.widget != widget) {
            continue;
        }
        any = true;
        const float u = playProgress(p);
        if (u < 0.0f) {
            continue;  // waiting for its delay
        }
        const Animation_t& a = m_animations[p.animation];
        AnimValue_t value;
        for (std::size_t bit = 0; bit < kGuiPropertyCount; ++bit) {
            if ((a.properties & (1u << bit)) != 0 && keyframeValue(gui, a, static_cast<EGuiProperty>(bit), u, value)) {
                writeProperty(s, static_cast<EGuiProperty>(bit), value);
            }
        }
    }
    Widget_t& w = gui.at(widget);
    w.flags = any ? (w.flags | kFlagAnimated) : (w.flags & ~kFlagAnimated);
}

}  // namespace zigzag::gui
