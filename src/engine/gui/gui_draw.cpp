#include "engine/gui/gui.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include <glm/glm.hpp>

// gui.dll: building the draw lists (one per root) and keeping the glyph atlas pages uploaded as draw2d textures.
// A root's list is rebuilt only when something in it changed; otherwise the stored list is submitted again.
namespace zigzag::gui {
namespace {

[[nodiscard]] bool sameRect(const Draw2DRect_t& a, const Draw2DRect_t& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

[[nodiscard]] Draw2DRect_t intersect(const Draw2DRect_t& a, const Draw2DRect_t& b) {
    if (a.width <= 0.0f) {
        return b;
    }
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.width, b.x + b.width);
    const float y1 = std::min(a.y + a.height, b.y + b.height);
    // An empty intersection keeps a tiny positive width so it still means "cut everything".
    return Draw2DRect_t{.x = x0, .y = y0, .width = std::max(x1 - x0, 0.0001f), .height = std::max(y1 - y0, 0.0f)};
}

[[nodiscard]] Draw2DRect_t shrink(const Draw2DRect_t& r, float by) {
    return Draw2DRect_t{.x = r.x + by, .y = r.y + by, .width = std::max(0.0f, r.width - 2.0f * by),
                        .height = std::max(0.0f, r.height - 2.0f * by)};
}

[[nodiscard]] uint8_t alphaOf(uint32_t rgba) { return static_cast<uint8_t>(rgba >> 24); }

[[nodiscard]] ETextAlignment toText(EGuiTextAlign align) {
    switch (align) {
        case EGuiTextAlign::kCenter: return ETextAlignment::kCenter;
        case EGuiTextAlign::kEnd: return ETextAlignment::kRight;
        case EGuiTextAlign::kStart: break;
    }
    return ETextAlignment::kLeft;
}

}  // namespace

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
FamilyId_t CGui::familyOf(uint32_t widget) const {
    const uint16_t font = m_widgets[widget].resolved.font.value_or(uint16_t{0});
    if (font < m_fontFamilies.size() && m_fontFamilies[font] != kNoFamily) {
        return m_fontFamilies[font];
    }
    return m_fontFamilies.empty() ? kNoFamily : m_fontFamilies[0];
}

LayoutOptions_t CGui::textOptions(uint32_t widget, float maxWidth) const {
    const Style_t& s = m_widgets[widget].resolved;
    const float size = s.fontSize.has_value() ? px(*s.fontSize, scaleOf(widget)) : 16.0f * scaleOf(widget);
    LayoutOptions_t options;
    options.shape.size = size;
    options.maxWidth = maxWidth;
    options.wrap = s.textWrap.value_or(false) ? ETextWrap::kWord : ETextWrap::kNone;
    options.align = toText(s.textAlign.value_or(EGuiTextAlign::kStart));
    options.ellipsis = s.ellipsis.value_or(false);
    options.lineHeight = std::round(size * s.lineHeight.value_or(1.2f));
    return options;
}

float CGui::lineHeightOf(uint32_t widget) {
    return textOptions(widget, 0.0f).lineHeight;
}

float CGui::textWidth(uint32_t widget, std::string_view text) {
    LayoutOptions_t options = textOptions(widget, 0.0f);
    options.wrap = ETextWrap::kNone;
    options.ellipsis = false;
    return m_text->measure(familyOf(widget), text, options).width;
}

TextLayout_t CGui::layoutText(uint32_t widget, std::string_view text, float maxWidth) {
    m_textUsed = true;
    return m_text->layout(familyOf(widget), text, textOptions(widget, maxWidth));
}

void CGui::drawLayout(const TextLayout_t& layout, glm::vec2 origin, uint32_t rgba) {
    origin = glm::vec2{std::round(origin.x), std::round(origin.y)};  // bitmap glyphs stay sharp on whole pixels
    for (const GlyphQuad_t& q : layout.quads) {
        if (q.page >= m_atlas.size()) {
            uploadAtlas();  // a page made by this layout: it needs a texture before a command can name it
        }
        if (q.page >= m_atlas.size()) {
            continue;
        }
        const AtlasPage_t& page = m_atlas[q.page];
        drawQuad(Draw2DRect_t{.x = origin.x + q.rect.x, .y = origin.y + q.rect.y, .width = q.rect.width, .height = q.rect.height},
                 Draw2DRect_t{.x = q.uv.x, .y = q.uv.y, .width = q.uv.width, .height = q.uv.height}, rgba, page.texture,
                 page.mode);
        ++m_draw.root->glyphs;
    }
}

void CGui::drawText(uint32_t widget, std::string_view text, const Draw2DRect_t& rect, uint32_t rgba, bool centerVertically) {
    if (text.empty() || alphaOf(rgba) == 0) {
        return;
    }
    const TextLayout_t layout = layoutText(widget, text, rect.width);
    const float y = centerVertically ? rect.y + (rect.height - layout.height) * 0.5f : rect.y;
    drawLayout(layout, glm::vec2{rect.x, y}, rgba);
}

void CGui::uploadAtlas() {
    const std::vector<TextAtlasPage_t> pages = m_text->atlasPages();
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const TextAtlasPage_t& page = pages[i];
        if (i >= m_atlas.size()) {
            const Draw2DTextureDesc_t desc{.width = page.width, .height = page.height, .format = EDraw2DFormat::kR8,
                                           .name = "gui glyph atlas"};
            m_atlas.push_back(AtlasPage_t{
                .texture = m_draw2d->createTexture(desc, page.pixels),
                .mode = page.raster == EGlyphRaster::kSdf ? EDraw2DMode::kSdf : EDraw2DMode::kAlpha,
                .version = page.version});
            ++m_stats.atlasUploads;
            continue;
        }
        const TextAtlasRows_t rows = m_text->changedRows(static_cast<uint32_t>(i), m_atlas[i].version);
        if (rows.height > 0) {
            m_draw2d->updateTexture(m_atlas[i].texture, 0, rows.y, page.width, rows.height, rowPixels(page, rows));
            ++m_stats.atlasUploads;
        }
        m_atlas[i].version = page.version;
    }
}

// ---------------------------------------------------------------------------
// Primitives
// ---------------------------------------------------------------------------
uint32_t CGui::fade(uint32_t rgba) const {
    if (m_draw.opacity >= 1.0f) {
        return rgba;
    }
    const auto a = static_cast<uint32_t>(std::lround(static_cast<float>(alphaOf(rgba)) * std::max(0.0f, m_draw.opacity)));
    return (rgba & 0x00FFFFFFu) | (a << 24);
}

void CGui::drawQuad(const Draw2DRect_t& rect, const Draw2DRect_t& uv, uint32_t rgba, Draw2DTexture_t texture,
                    EDraw2DMode mode) {
    const uint32_t color = fade(rgba);
    if (alphaOf(color) == 0 || rect.width <= 0.0f || rect.height <= 0.0f) {
        return;
    }
    const Draw2DRect_t& s = m_draw.scissor;
    const Draw2DRect_t onScreen = screenRect(rect);
    if (s.width > 0.0f && (onScreen.x >= s.x + s.width || onScreen.y >= s.y + s.height || onScreen.x + onScreen.width <= s.x ||
                           onScreen.y + onScreen.height <= s.y)) {
        return;  // cut away whole
    }
    Root_t& r = *m_draw.root;
    const auto base = static_cast<uint32_t>(r.vertices.size());
    std::array<glm::vec2, 4> corners{glm::vec2{rect.x, rect.y}, glm::vec2{rect.x + rect.width, rect.y},
                                     glm::vec2{rect.x + rect.width, rect.y + rect.height}, glm::vec2{rect.x, rect.y + rect.height}};
    if (m_draw.transformed) {
        for (glm::vec2& c : corners) {
            const glm::vec3 p = m_draw.transform * glm::vec3{c, 1.0f};
            c = glm::vec2{p.x, p.y};
        }
    }
    r.vertices.push_back({.position = corners[0], .uv = {uv.x, uv.y}, .color = color});
    r.vertices.push_back({.position = corners[1], .uv = {uv.x + uv.width, uv.y}, .color = color});
    r.vertices.push_back({.position = corners[2], .uv = {uv.x + uv.width, uv.y + uv.height}, .color = color});
    r.vertices.push_back({.position = corners[3], .uv = {uv.x, uv.y + uv.height}, .color = color});
    const auto first = static_cast<uint32_t>(r.indices.size());
    for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
        r.indices.push_back(base + i);
    }
    if (!r.commands.empty()) {
        Draw2DCommand_t& last = r.commands.back();
        if (last.texture == texture && last.mode == mode && sameRect(last.scissor, m_draw.scissor) &&
            sameRect(last.clip, m_draw.clip) && last.clipRadius == m_draw.clipRadius &&
            last.firstIndex + last.indexCount == first) {
            last.indexCount += 6;
            return;
        }
    }
    r.commands.push_back(Draw2DCommand_t{.texture = texture,
                                         .mode = mode,
                                         .scissor = m_draw.scissor,
                                         .clip = m_draw.clip,
                                         .clipRadius = m_draw.clipRadius,
                                         .firstIndex = first,
                                         .indexCount = 6});
}

void CGui::drawRect(const Draw2DRect_t& rect, uint32_t rgba, float radius) {
    if (radius <= 0.0f) {
        drawQuad(rect, {}, rgba, kNoDraw2DTexture, EDraw2DMode::kColor);
        return;
    }
    // Rounded: the rounded mask of draw2d cuts the corners (it replaces an outer rounded clip for this quad). Under a
    // transform the mask is the transformed box's bounds (exact for translate and scale, not for rotation).
    const Draw2DRect_t clip = m_draw.clip;
    const float clipRadius = m_draw.clipRadius;
    m_draw.clip = screenRect(rect);
    m_draw.clipRadius = m_draw.transformed ? radius * std::sqrt(std::abs(glm::determinant(glm::mat2{m_draw.transform}))) : radius;
    drawQuad(rect, {}, rgba, kNoDraw2DTexture, EDraw2DMode::kColor);
    m_draw.clip = clip;
    m_draw.clipRadius = clipRadius;
}

// Four edge quads (square corners).
void CGui::drawBorder(const Draw2DRect_t& r, float width, uint32_t rgba, float /*radius*/) {
    if (width <= 0.0f) {
        return;
    }
    drawRect({r.x, r.y, r.width, width}, rgba, 0.0f);
    drawRect({r.x, r.y + r.height - width, r.width, width}, rgba, 0.0f);
    drawRect({r.x, r.y + width, width, r.height - 2.0f * width}, rgba, 0.0f);
    drawRect({r.x + r.width - width, r.y + width, width, r.height - 2.0f * width}, rgba, 0.0f);
}

void CGui::drawImage(const Draw2DRect_t& rect, const GuiImage_t& image, uint32_t rgba, float scale) {
    if (image.texture == kNoDraw2DTexture) {
        return;
    }
    const bool sliced = image.sliceLeft > 0.0f || image.sliceTop > 0.0f || image.sliceRight > 0.0f || image.sliceBottom > 0.0f;
    if (!sliced || image.size.x <= 0.0f || image.size.y <= 0.0f) {
        drawQuad(rect, image.uv, rgba, image.texture, EDraw2DMode::kColor);
        return;
    }
    // Nine slices: borders keep their size (texture pixels * scale), the middle stretches.
    const std::array<float, 4> xs{rect.x, rect.x + image.sliceLeft * scale, rect.x + rect.width - image.sliceRight * scale,
                                  rect.x + rect.width};
    const std::array<float, 4> ys{rect.y, rect.y + image.sliceTop * scale, rect.y + rect.height - image.sliceBottom * scale,
                                  rect.y + rect.height};
    const float du = image.uv.width / image.size.x;
    const float dv = image.uv.height / image.size.y;
    const std::array<float, 4> us{image.uv.x, image.uv.x + image.sliceLeft * du,
                                  image.uv.x + image.uv.width - image.sliceRight * du, image.uv.x + image.uv.width};
    const std::array<float, 4> vs{image.uv.y, image.uv.y + image.sliceTop * dv,
                                  image.uv.y + image.uv.height - image.sliceBottom * dv, image.uv.y + image.uv.height};
    for (std::size_t y = 0; y < 3; ++y) {
        for (std::size_t x = 0; x < 3; ++x) {
            drawQuad({xs[x], ys[y], xs[x + 1] - xs[x], ys[y + 1] - ys[y]},
                     {us[x], vs[y], us[x + 1] - us[x], vs[y + 1] - vs[y]}, rgba, image.texture, EDraw2DMode::kColor);
        }
    }
}

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------
void CGui::drawWidget(uint32_t widget, DrawState_t state) {
    if ((m_widgets[widget].flags & kFlagVisible) == 0) {
        return;
    }
    const float k = scaleOf(widget);
    {
        const Widget_t& w = m_widgets[widget];
        const Style_t& s = w.resolved;
        state.opacity *= std::clamp(s.opacity.value_or(1.0f), 0.0f, 1.0f);
        if (s.transform.has_value()) {
            state.transform = state.transform * widgetTransform(widget);
            state.transformed = true;
        }
        m_draw = state;
        const Draw2DRect_t rect = w.rect;
        const float radius = s.cornerRadius.has_value() ? px(*s.cornerRadius, k) : 0.0f;
        const float border = s.borderWidth.has_value() ? px(*s.borderWidth, k) : 0.0f;
        const uint32_t background = color(s.background, 0);
        const uint32_t borderColor = color(s.borderColor, 0);
        if (widgetType(w.type).drawsParts) {
            // the type's draw() uses these colours for its track / box
        } else if (border > 0.0f && alphaOf(borderColor) != 0 && radius > 0.0f && alphaOf(background) != 0) {
            drawRect(rect, borderColor, radius);
            drawRect(shrink(rect, border), background, std::max(0.0f, radius - border));
        } else {
            drawRect(rect, background, radius);
            if (border > 0.0f && alphaOf(borderColor) != 0) {
                drawBorder(rect, border, borderColor, radius);
            }
        }
        if (s.image.has_value()) {
            drawImage(rect, *s.image, color(s.imageTint, 0xFFFFFFFFu), k);
        }
    }
    if (const auto draw = widgetType(m_widgets[widget].type).draw) {
        draw(*this, widget);
    }

    // Children, cut to this widget when it clips.
    const Widget_t& w = m_widgets[widget];
    const EWidget type = w.type;
    const bool clips = w.resolved.clip.value_or(false) || type == EWidget::kScrollView || type == EWidget::kList ||
                       type == EWidget::kTextInput;
    DrawState_t inner = state;
    if (clips) {
        m_draw = state;
        const Draw2DRect_t box = screenRect(w.rect);  // scissors are screen rectangles: a rotated clip uses its bounds
        inner.scissor = intersect(state.scissor, box);
        const float radius = w.resolved.cornerRadius.has_value() ? px(*w.resolved.cornerRadius, k) : 0.0f;
        if (radius > 0.0f) {
            inner.clip = box;
            inner.clipRadius = radius;
        }
    }
    for (uint32_t c = m_widgets[widget].firstChild; c != kNone; c = m_widgets[c].next) {
        if ((m_widgets[c].flags & kFlagOverlay) == 0) {
            drawWidget(c, inner);
        }
    }
    m_draw = state;

    // Scroll bars over the content.
    const Widget_t& v = m_widgets[widget];
    if (type == EWidget::kScrollView || type == EWidget::kList) {
        const float bar = 6.0f * k;
        const uint32_t thumb = packColor(255, 255, 255, 110);
        if (v.content.y > v.rect.height + 0.5f) {
            const float length = std::max(bar * 2.0f, v.rect.height * v.rect.height / v.content.y);
            const float range = v.content.y - v.rect.height;
            const float y = v.rect.y + (v.scroll.y / range) * (v.rect.height - length);
            drawRect({v.rect.x + v.rect.width - bar, y, bar, length}, thumb, bar * 0.5f);
        }
        if (v.content.x > v.rect.width + 0.5f) {
            const float length = std::max(bar * 2.0f, v.rect.width * v.rect.width / v.content.x);
            const float range = v.content.x - v.rect.width;
            const float x = v.rect.x + (v.scroll.x / range) * (v.rect.width - length);
            drawRect({x, v.rect.y + v.rect.height - bar, length, bar}, thumb, bar * 0.5f);
        }
    }
    if (m_debugBounds) {
        drawBorder(m_widgets[widget].rect, 1.0f, packColor(255, 0, 255, 200), 0.0f);
    }
}

void CGui::buildList(Root_t& root) {
    root.vertices.clear();
    root.indices.clear();
    root.commands.clear();
    root.glyphs = 0;
    const DrawState_t state{.root = &root, .transformed = root.transformed, .transform = root.transform};
    drawWidget(root.widget, state);

    // Overlays: open tooltips, then an open dropdown's popup, above everything and not cut by their parents (nor
    // transformed by them: only the root's transform applies).
    for (uint32_t i = 1; i < m_widgets.size(); ++i) {
        const Widget_t& w = m_widgets[i];
        if (w.alive && w.root == root.widget && (w.flags & kFlagOverlay) != 0 && effectivelyVisible(i)) {
            drawWidget(i, state);
        }
    }
    if (m_openDropdown != kNone && m_widgets[m_openDropdown].root == root.widget) {
        const uint32_t d = m_openDropdown;
        m_draw = state;
        const Draw2DRect_t popup = dropdownPopupRect(d);
        const float k = scaleOf(d);
        drawRect(popup, color(m_widgets[d].resolved.background, packColor(40, 44, 52)), 4.0f * k);
        drawBorder(popup, 1.0f * k, packColor(90, 96, 110), 0.0f);
        const float line = lineHeightOf(d);
        const float pad = 6.0f * k;
        const Extra_t& e = m_extras[m_widgets[d].extra];
        const uint32_t textColor = color(m_widgets[d].resolved.textColor, 0xFFFFFFFFu);
        for (std::size_t item = 0; item < e.items.size(); ++item) {
            const Draw2DRect_t row{popup.x, popup.y + pad + static_cast<float>(item) * line, popup.width, line};
            if (static_cast<int64_t>(item) == e.hoverItem || static_cast<int64_t>(item) == m_widgets[d].selected) {
                drawRect(row, static_cast<int64_t>(item) == e.hoverItem ? packColor(70, 110, 200) : packColor(60, 66, 80), 0.0f);
            }
            drawText(d, m_extras[m_widgets[d].extra].items[item], {row.x + pad, row.y, row.width - 2.0f * pad, row.height},
                     textColor, true);
        }
    }
}

void CGui::draw() {
    m_stats.listsBuilt = 0;
    m_stats.listsSubmitted = 0;
    m_stats.drawCommands = 0;
    m_stats.vertices = 0;
    m_stats.glyphs = 0;
    m_stats.atlasUploads = 0;
    if (!m_initialized) {
        return;
    }
    // The text module dropped its atlas: every page texture and every stored list is stale.
    const uint32_t generation = m_text->stats().atlasGeneration;
    if (generation != m_atlasGeneration) {
        for (const AtlasPage_t& page : m_atlas) {
            m_draw2d->destroyTexture(page.texture);
        }
        m_atlas.clear();
        m_atlasGeneration = generation;
        for (Root_t& r : m_roots) {
            r.drawDirty = true;
        }
    }
    m_order.clear();
    for (uint32_t i = 0; i < m_roots.size(); ++i) {
        m_order.push_back(i);
    }
    // Not stable_sort: it may allocate. Ties keep creation order through the index.
    std::ranges::sort(m_order, [this](uint32_t a, uint32_t b) {
        return m_roots[a].priority != m_roots[b].priority ? m_roots[a].priority < m_roots[b].priority : a < b;
    });
    for (uint32_t i : m_order) {
        Root_t& r = m_roots[i];
        if (r.visible && !r.drawnByHost && r.drawDirty) {
            buildList(r);
            r.drawDirty = false;
            ++m_stats.listsBuilt;
        }
    }
    if (m_textUsed) {
        uploadAtlas();  // glyphs added while the lists were built
        m_textUsed = false;
    }
    for (uint32_t i : m_order) {
        const Root_t& r = m_roots[i];
        if (!r.visible || r.drawnByHost || r.commands.empty()) {
            continue;
        }
        m_draw2d->submit(Draw2DList_t{.vertices = r.vertices, .indices = r.indices, .commands = r.commands});
        ++m_stats.listsSubmitted;
        m_stats.drawCommands += static_cast<uint32_t>(r.commands.size());
        m_stats.vertices += static_cast<uint32_t>(r.vertices.size());
        m_stats.glyphs += r.glyphs;
    }
}

void CGui::drawRoot(WidgetId_t root) {
    const uint32_t i = resolve(root);
    if (!m_initialized || i == kNone || m_widgets[i].type != EWidget::kRoot) {
        return;
    }
    Root_t& r = *rootState(i);
    if (r.drawDirty) {
        buildList(r);
        r.drawDirty = false;
        ++m_stats.listsBuilt;
    }
    if (m_textUsed) {
        uploadAtlas();
        m_textUsed = false;
    }
    if (!r.commands.empty()) {
        m_draw2d->submit(Draw2DList_t{.vertices = r.vertices, .indices = r.indices, .commands = r.commands});
        ++m_stats.listsSubmitted;
    }
}

// ---------------------------------------------------------------------------
// Transforms (visual only: drawing and hit testing)
// ---------------------------------------------------------------------------
glm::mat3 CGui::widgetTransform(uint32_t widget) const {
    const Widget_t& w = m_widgets[widget];
    if (!w.resolved.transform.has_value()) {
        return glm::mat3{1.0f};
    }
    const GuiTransform_t& t = *w.resolved.transform;
    const float k = scaleOf(widget);
    const glm::vec2 pivot{w.rect.x + t.origin.x * w.rect.width, w.rect.y + t.origin.y * w.rect.height};
    const float angle = glm::radians(t.rotate);
    const float c = std::cos(angle);
    const float s = std::sin(angle);
    // p' = pivot + translate + R * S * (p - pivot)   (columns of a 2D affine mat3)
    const glm::mat2 rs = glm::mat2{c, s, -s, c} * glm::mat2{t.scale.x, 0.0f, 0.0f, t.scale.y};
    const glm::vec2 offset = pivot + t.translate * k - rs * pivot;
    return glm::mat3{glm::vec3{rs[0], 0.0f}, glm::vec3{rs[1], 0.0f}, glm::vec3{offset, 1.0f}};
}

glm::mat3 CGui::rootTransformOf(uint32_t widget) const {
    const uint32_t root = m_widgets[widget].root;
    for (const Root_t& r : m_roots) {
        if (r.widget == root) {
            return r.transform;
        }
    }
    return glm::mat3{1.0f};
}

glm::vec2 CGui::toLocal(uint32_t widget, glm::vec2 rootPoint) const {
    // Ancestors from the root down (few levels: collect on the stack of a small array, deeper ones are skipped).
    std::array<uint32_t, 64> chain{};
    std::size_t count = 0;
    for (uint32_t n = widget; n != kNone && count < chain.size(); n = m_widgets[n].parent) {
        if (m_widgets[n].resolved.transform.has_value()) {
            chain[count++] = n;
        }
    }
    glm::vec2 p = rootPoint;
    while (count > 0) {
        const glm::vec3 q = glm::inverse(widgetTransform(chain[--count])) * glm::vec3{p, 1.0f};
        p = glm::vec2{q.x, q.y};
    }
    return p;
}

glm::vec2 CGui::pointerInRoot(uint32_t widget) const {
    if (m_pointerRoot != kNone) {
        return m_pointer;  // pointerMoveInRoot: already in that root's space
    }
    const glm::mat3 transform = rootTransformOf(widget);
    if (transform == glm::mat3{1.0f}) {
        return m_pointer;
    }
    const glm::vec3 q = glm::inverse(transform) * glm::vec3{m_pointer, 1.0f};
    return glm::vec2{q.x, q.y};
}

Draw2DRect_t CGui::screenRect(const Draw2DRect_t& rect) const {
    if (!m_draw.transformed) {
        return rect;
    }
    glm::vec2 lo{std::numeric_limits<float>::max()};
    glm::vec2 hi{std::numeric_limits<float>::lowest()};
    for (const glm::vec2 c : {glm::vec2{rect.x, rect.y}, glm::vec2{rect.x + rect.width, rect.y},
                              glm::vec2{rect.x, rect.y + rect.height}, glm::vec2{rect.x + rect.width, rect.y + rect.height}}) {
        const glm::vec3 p = m_draw.transform * glm::vec3{c, 1.0f};
        lo = glm::min(lo, glm::vec2{p.x, p.y});
        hi = glm::max(hi, glm::vec2{p.x, p.y});
    }
    return Draw2DRect_t{.x = lo.x, .y = lo.y, .width = hi.x - lo.x, .height = hi.y - lo.y};
}

}  // namespace zigzag::gui
