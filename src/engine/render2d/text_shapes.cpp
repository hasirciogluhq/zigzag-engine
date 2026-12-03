// 2D text (layouts from text.dll, pages as draw2d R8 textures) and debug shapes.
#include "engine/render2d/renderer2d.hpp"

#include <cmath>
#include <vector>

#include <glm/geometric.hpp>

namespace zigzag {

namespace {

constexpr uint32_t kCircleSegments = 32;

}  // namespace

// --- text ---

void CRenderer2D::submitText(Font2DId_t font, std::string_view utf8, const Text2D_t& text) {
    const FontEntry_t* entry = m_fonts.find(font.index, font.generation);
    if (!m_inFrame || m_text == nullptr || entry == nullptr || utf8.empty()) {
        return;
    }
    const float em = text.size > 0.0f ? text.size : entry->size / m_pixelsPerUnit;
    const float unitsPerPixel = em / entry->size;
    LayoutOptions_t options;
    options.shape.size = entry->size;
    options.maxWidth = text.maxWidth > 0.0f ? text.maxWidth / unitsPerPixel : 0.0f;
    options.align = text.align;
    TextLayout_t layout = m_text->layout(entry->family, utf8, options);
    const float radius = glm::length(glm::vec2{layout.width, layout.height}) * unitsPerPixel;
    m_texts.push_back({.quads = std::move(layout.quads), .style = text, .unitsPerPixel = unitsPerPixel});
    addItem({.kind = EItem::kText,
             .index = static_cast<uint32_t>(m_texts.size() - 1),
             .layer = text.layer,
             .order = text.order,
             .y = text.position.y,
             .bounds = math2d::rectFromCenter(text.position, glm::vec2{radius})});
}

// New pages become textures; a changed page uploads only the rows changed since the version this renderer last
// uploaded (other drawers share the atlas and keep their own versions). A new atlas generation drops every page.
void CRenderer2D::uploadTextPages() {
    if (m_text == nullptr) {
        return;
    }
    const uint32_t generation = m_text->stats().atlasGeneration;
    if (generation != m_atlasGeneration) {
        for (const PageTexture_t& page : m_pages) {
            m_draw2d->destroyTexture(page.id);
        }
        m_pages.clear();
        m_atlasGeneration = generation;
    }
    const std::vector<TextAtlasPage_t> pages = m_text->atlasPages();
    for (std::size_t i = 0; i < pages.size(); ++i) {
        const TextAtlasPage_t& page = pages[i];
        if (i >= m_pages.size()) {
            const Draw2DTexture_t id = m_draw2d->createTexture(
                {.width = page.width, .height = page.height, .format = EDraw2DFormat::kR8, .filter = EDraw2DFilter::kLinear, .name = "render2d glyphs"},
                page.pixels);
            m_pages.push_back({.id = id, .version = page.version, .raster = page.raster});
            continue;
        }
        PageTexture_t& known = m_pages[i];
        const TextAtlasRows_t rows = m_text->changedRows(static_cast<uint32_t>(i), known.version);
        if (rows.height > 0) {
            (void)m_draw2d->updateTexture(known.id, 0, rows.y, page.width, rows.height, rowPixels(page, rows));
        }
        known.version = page.version;
    }
}

void CRenderer2D::appendText(ListBuilder_t& builder, const TextItem_t& text, const ViewState_t& state, const glm::mat3x2& matrix) {
    const uint32_t color = packColor(text.style.color);
    const glm::vec2 scale{text.unitsPerPixel, text.unitsPerPixel * state.ySign};
    const glm::vec2 origin = text.style.position;
    for (const GlyphQuad_t& quad : text.quads) {
        if (quad.page >= m_pages.size()) {
            continue;
        }
        const PageTexture_t& page = m_pages[quad.page];
        const EDraw2DMode mode = page.raster == EGlyphRaster::kSdf ? EDraw2DMode::kSdf : EDraw2DMode::kAlpha;
        const TextRect_t& r = quad.rect;
        const TextRect_t& t = quad.uv;
        builder.use(page.id, mode, EDraw2DBlend::kAlpha, matrix, state.scissor);
        builder.quad({Draw2DVertex_t{.position = origin + glm::vec2{r.x, r.y} * scale, .uv = {t.x, t.y}, .color = color},
                      Draw2DVertex_t{.position = origin + glm::vec2{r.x + r.width, r.y} * scale, .uv = {t.x + t.width, t.y}, .color = color},
                      Draw2DVertex_t{.position = origin + glm::vec2{r.x + r.width, r.y + r.height} * scale,
                                     .uv = {t.x + t.width, t.y + t.height},
                                     .color = color},
                      Draw2DVertex_t{.position = origin + glm::vec2{r.x, r.y + r.height} * scale, .uv = {t.x, t.y + t.height}, .color = color}});
    }
}

// --- debug shapes ---

void CRenderer2D::submitLine(glm::vec2 from, glm::vec2 to, const glm::vec4& color) {
    if (m_inFrame) {
        m_shapes.push_back({.kind = EShape::kLine, .a = from, .b = to, .color = color});
    }
}

void CRenderer2D::submitRect(const math2d::Rect_t& rect, const glm::vec4& color, bool filled) {
    if (m_inFrame) {
        m_shapes.push_back({.kind = EShape::kRect, .a = rect.min, .b = rect.max, .color = color, .filled = filled});
    }
}

void CRenderer2D::submitCircle(glm::vec2 center, float radius, const glm::vec4& color, bool filled) {
    if (m_inFrame && radius > 0.0f) {
        m_shapes.push_back({.kind = EShape::kCircle, .a = center, .b = {radius, 0.0f}, .color = color, .filled = filled});
    }
}

// Built in target pixels (lines one pixel wide at any zoom), on top of the camera's image.
void CRenderer2D::appendShapes(ListBuilder_t& builder, const ViewState_t& state, const glm::mat3x2& matrix) {
    if (m_shapes.empty() || !variable(kVarDebugShapes, true)) {
        return;
    }
    builder.use(kNoDraw2DTexture, EDraw2DMode::kColor, EDraw2DBlend::kAlpha, glm::mat3x2{1.0f}, state.scissor);
    const auto pixel = [&](glm::vec2 world) { return glm::vec2{matrix * glm::vec3{world, 1.0f}}; };
    const auto line = [&](glm::vec2 a, glm::vec2 b, uint32_t color) {
        const glm::vec2 d = b - a;
        const float length = glm::length(d);
        const glm::vec2 along = length > 0.0f ? d / length * 0.5f : glm::vec2{0.5f, 0.0f};
        const glm::vec2 across{-along.y, along.x};
        a -= along;
        b += along;
        builder.quad({Draw2DVertex_t{.position = a + across, .color = color}, Draw2DVertex_t{.position = b + across, .color = color},
                      Draw2DVertex_t{.position = b - across, .color = color}, Draw2DVertex_t{.position = a - across, .color = color}});
    };
    std::vector<Draw2DVertex_t> fan;
    std::vector<uint32_t> fanIndices;
    for (const Shape_t& shape : m_shapes) {
        const uint32_t color = packColor(shape.color);
        switch (shape.kind) {
            case EShape::kLine:
                line(pixel(shape.a), pixel(shape.b), color);
                break;
            case EShape::kRect: {
                const std::array<glm::vec2, 4> corners{pixel(shape.a), pixel({shape.b.x, shape.a.y}), pixel(shape.b), pixel({shape.a.x, shape.b.y})};
                if (shape.filled) {
                    builder.quad({Draw2DVertex_t{.position = corners[0], .color = color}, Draw2DVertex_t{.position = corners[1], .color = color},
                                  Draw2DVertex_t{.position = corners[2], .color = color}, Draw2DVertex_t{.position = corners[3], .color = color}});
                } else {
                    for (uint32_t i = 0; i < 4; ++i) {
                        line(corners[i], corners[(i + 1) % 4], color);
                    }
                }
                break;
            }
            case EShape::kCircle: {
                fan.clear();
                fanIndices.clear();
                fan.push_back({.position = pixel(shape.a), .color = color});
                for (uint32_t i = 0; i <= kCircleSegments; ++i) {
                    const float angle = 6.28318530718f * static_cast<float>(i) / static_cast<float>(kCircleSegments);
                    fan.push_back({.position = pixel(shape.a + shape.b.x * glm::vec2{std::cos(angle), std::sin(angle)}), .color = color});
                }
                if (shape.filled) {
                    for (uint32_t i = 1; i <= kCircleSegments; ++i) {
                        fanIndices.insert(fanIndices.end(), {0u, i, i + 1});
                    }
                    builder.mesh(fan, fanIndices);
                } else {
                    for (uint32_t i = 1; i <= kCircleSegments; ++i) {
                        line(fan[i].position, fan[i + 1].position, color);
                    }
                }
                break;
            }
        }
    }
}

}  // namespace zigzag
