#pragma once

#include "engine/interface/i_text.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <hb.h>

// Pure text work of text.dll: shaping a paragraph (SheenBidi + HarfBuzz) and laying shaped paragraphs out into
// lines (breaking, bidi reordering, alignment, ellipsis) plus the caret geometry. No atlas, no FreeType, no state.
namespace zigzag::text {

// A family member as the shaper sees it. The hb_font_t scale is set to unitsPerEm (positions in font units).
struct ShapeFont_t {
    FontId_t id = kNoFont;
    hb_font_t* font = nullptr;
    float unitsPerEm = 1.0f;
};

// Advances and offsets in em (font units / unitsPerEm): pixels = em * size.
struct Glyph_t {
    FontId_t font = kNoFont;
    uint32_t glyph = 0;
    float advance = 0.0f;
    float offsetX = 0.0f;
    float offsetY = 0.0f;  // +y down
};

// One HarfBuzz cluster. Its glyphs are contiguous in Paragraph_t::glyphs, in visual order.
struct Cluster_t {
    uint32_t start = 0;  // bytes of the paragraph, [start, end)
    uint32_t end = 0;
    float advance = 0.0f;  // em
    uint32_t firstGlyph = 0;
    uint32_t glyphCount = 0;
    uint8_t level = 0;        // bidi level
    bool space = false;       // whitespace: hangs at a line end, stretches when justified
    bool breakAfter = false;  // a word-wrap opportunity after it
};

// Clusters in logical order; they cover the paragraph without gaps.
struct Paragraph_t {
    std::vector<Glyph_t> glyphs;
    std::vector<Cluster_t> clusters;
    uint8_t baseLevel = 0;
};

// One paragraph (no '\n' handling: the caller splits). fonts: the family, fallback order. Never empty.
[[nodiscard]] Paragraph_t shapeParagraph(std::string_view text, std::span<const ShapeFont_t> fonts, const ShapeOptions_t& options);

// --- layout ---

struct ParagraphRef_t {
    const Paragraph_t* paragraph = nullptr;
    uint32_t offset = 0;  // byte of the whole text where it starts
};

// Pixels at the layout's size.
struct LineMetrics_t {
    float ascent = 0.0f;   // positive
    float descent = 0.0f;  // negative
    float lineHeight = 0.0f;
};

// A glyph placed on a line, before it has atlas pixels.
struct PlacedGlyph_t {
    FontId_t font = kNoFont;
    uint32_t glyph = 0;
    float x = 0.0f;        // pen + offset (pixels from the layout origin)
    float offsetY = 0.0f;  // from the baseline, +y down
    float pen = 0.0f;
    float advance = 0.0f;
    uint32_t byteStart = 0;  // its cluster, bytes of the whole text
    uint32_t byteEnd = 0;
    uint32_t line = 0;
    uint8_t level = 0;
};

struct LaidOut_t {
    TextLayout_t layout;  // quads empty, lines' firstQuad / quadCount still 0
    std::vector<PlacedGlyph_t> glyphs;  // line by line, visual order
};

// ellipsis: the shaped "…" (used only when options.ellipsis cuts a line).
[[nodiscard]] LaidOut_t layoutParagraphs(std::span<const ParagraphRef_t> paragraphs, const Paragraph_t& ellipsis,
                                         const LayoutOptions_t& options, const LineMetrics_t& metrics, uint32_t textLength);

// --- caret geometry (pure) ---

[[nodiscard]] TextCaret_t caret(const TextLayout_t& layout, uint32_t byteIndex);
[[nodiscard]] uint32_t hitTest(const TextLayout_t& layout, glm::vec2 point);
[[nodiscard]] std::vector<TextRect_t> selectionRects(const TextLayout_t& layout, uint32_t byteStart, uint32_t byteEnd);
[[nodiscard]] uint32_t nextCaretStop(const TextLayout_t& layout, uint32_t byteIndex);
[[nodiscard]] uint32_t previousCaretStop(const TextLayout_t& layout, uint32_t byteIndex);

}  // namespace zigzag::text
