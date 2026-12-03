#include "engine/text/shaping.hpp"

#include <algorithm>
#include <cmath>

namespace zigzag::text {
namespace {

// A line before placement: clusters [first, end) of one paragraph.
struct LineRange_t {
    std::size_t paragraph = 0;
    uint32_t first = 0;
    uint32_t end = 0;
    bool lastOfParagraph = false;
    bool ellipsis = false;
};

// One cluster in visual order.
struct VisualCluster_t {
    const Paragraph_t* paragraph = nullptr;
    const Cluster_t* cluster = nullptr;
    uint32_t offset = 0;  // byte of the whole text where its paragraph starts
    uint8_t level = 0;
    bool ellipsis = false;
};

float advanceOf(const Cluster_t& cluster, float size) {
    return cluster.advance * size;
}

// Width without trailing spaces.
float contentWidth(const Paragraph_t& paragraph, uint32_t first, uint32_t end, float size) {
    while (end > first && paragraph.clusters[end - 1].space) {
        --end;
    }
    float width = 0.0f;
    for (uint32_t i = first; i < end; ++i) {
        width += advanceOf(paragraph.clusters[i], size);
    }
    return width;
}

float fullWidth(const Paragraph_t& paragraph, float size) {
    float width = 0.0f;
    for (const Cluster_t& cluster : paragraph.clusters) {
        width += advanceOf(cluster, size);
    }
    return width;
}

// Greedy line breaking of one paragraph.
void breakParagraph(const Paragraph_t& paragraph, std::size_t index, const LayoutOptions_t& options, std::vector<LineRange_t>& lines) {
    const auto count = static_cast<uint32_t>(paragraph.clusters.size());
    const float size = options.shape.size;
    if (options.wrap == ETextWrap::kNone || options.maxWidth <= 0.0f) {
        lines.push_back({index, 0, count, true});
        return;
    }
    uint32_t lineStart = 0;
    uint32_t lastBreak = 0;  // a break position after lineStart, 0 / lineStart = none
    float width = 0.0f;
    for (uint32_t i = 0; i < count; ++i) {
        const Cluster_t& cluster = paragraph.clusters[i];
        const float advance = advanceOf(cluster, size);
        if (!cluster.space && i > lineStart && width + advance > options.maxWidth) {
            const uint32_t breakAt = options.wrap == ETextWrap::kWord && lastBreak > lineStart ? lastBreak : i;
            lines.push_back({index, lineStart, breakAt, false});
            lineStart = breakAt;
            width = 0.0f;
            for (uint32_t k = breakAt; k < i; ++k) {
                width += advanceOf(paragraph.clusters[k], size);
            }
        }
        width += advance;
        if (options.wrap == ETextWrap::kCharacter || cluster.breakAfter) {
            lastBreak = i + 1;
        }
    }
    lines.push_back({index, lineStart, count, true});
}

// Cuts the end of a line so that it and the ellipsis fit maxWidth (0: no limit).
void cutForEllipsis(const Paragraph_t& paragraph, LineRange_t& line, float ellipsisWidth, const LayoutOptions_t& options) {
    line.ellipsis = true;
    const float size = options.shape.size;
    while (line.end > line.first && paragraph.clusters[line.end - 1].space) {
        --line.end;
    }
    if (options.maxWidth <= 0.0f) {
        return;
    }
    while (line.end > line.first && contentWidth(paragraph, line.first, line.end, size) + ellipsisWidth > options.maxWidth) {
        --line.end;
        while (line.end > line.first && paragraph.clusters[line.end - 1].space) {
            --line.end;
        }
    }
}

// Unicode bidi rule L2: reverse every run at each level from the highest down to the lowest odd one.
void reorder(std::vector<VisualCluster_t>& clusters) {
    if (clusters.empty()) {
        return;
    }
    uint8_t highest = 0;
    uint8_t lowestOdd = 255;
    for (const VisualCluster_t& cluster : clusters) {
        highest = std::max(highest, cluster.level);
        if ((cluster.level & 1) != 0) {
            lowestOdd = std::min(lowestOdd, cluster.level);
        }
    }
    for (int level = highest; level >= lowestOdd && level > 0; --level) {
        for (std::size_t i = 0; i < clusters.size();) {
            if (clusters[i].level < level) {
                ++i;
                continue;
            }
            std::size_t end = i;
            while (end < clusters.size() && clusters[end].level >= level) {
                ++end;
            }
            std::reverse(clusters.begin() + static_cast<std::ptrdiff_t>(i), clusters.begin() + static_cast<std::ptrdiff_t>(end));
            i = end;
        }
    }
}

// The clusters of a line in visual order. Trailing spaces take the paragraph level (rule L1).
std::vector<VisualCluster_t> visualOrder(const Paragraph_t& paragraph, uint32_t offset, const LineRange_t& line, const Paragraph_t& ellipsis) {
    std::vector<VisualCluster_t> result;
    for (uint32_t i = line.first; i < line.end; ++i) {
        result.push_back({&paragraph, &paragraph.clusters[i], offset, paragraph.clusters[i].level, false});
    }
    for (std::size_t i = result.size(); i > 0 && result[i - 1].cluster->space; --i) {
        result[i - 1].level = paragraph.baseLevel;
    }
    if (line.ellipsis) {
        for (const Cluster_t& cluster : ellipsis.clusters) {
            result.push_back({&ellipsis, &cluster, offset, paragraph.baseLevel, true});
        }
    }
    reorder(result);
    return result;
}

uint32_t countInnerSpaces(const Paragraph_t& paragraph, const LineRange_t& line) {
    uint32_t end = line.end;
    while (end > line.first && paragraph.clusters[end - 1].space) {
        --end;
    }
    uint32_t spaces = 0;
    for (uint32_t i = line.first; i < end; ++i) {
        spaces += paragraph.clusters[i].space ? 1 : 0;
    }
    return spaces;
}

struct LineGeometry_t {
    float width = 0.0f;     // content (+ ellipsis)
    float trailing = 0.0f;  // width of the hanging trailing spaces
};

LineGeometry_t measureLine(const Paragraph_t& paragraph, const LineRange_t& line, float ellipsisWidth, float size) {
    LineGeometry_t geometry;
    geometry.width = contentWidth(paragraph, line.first, line.end, size) + (line.ellipsis ? ellipsisWidth : 0.0f);
    for (uint32_t i = line.end; i > line.first && paragraph.clusters[i - 1].space; --i) {
        geometry.trailing += advanceOf(paragraph.clusters[i - 1], size);
    }
    return geometry;
}

float alignShift(ETextAlignment align, float boxWidth, float width) {
    switch (align) {
        case ETextAlignment::kCenter: return (boxWidth - width) * 0.5f;
        case ETextAlignment::kRight: return boxWidth - width;
        default: return 0.0f;
    }
}

// Places one line's glyphs and clusters.
void placeLine(const ParagraphRef_t& ref, const LineRange_t& line, const Paragraph_t& ellipsis, const LayoutOptions_t& options,
               float boxWidth, uint32_t lineIndex, LaidOut_t& out) {
    const Paragraph_t& paragraph = *ref.paragraph;
    const float size = options.shape.size;
    const float ellipsisWidth = fullWidth(ellipsis, size);
    const LineGeometry_t geometry = measureLine(paragraph, line, ellipsisWidth, size);
    TextLine_t& textLine = out.layout.lines[lineIndex];
    const bool rtl = (paragraph.baseLevel & 1) != 0;

    float spaceExtra = 0.0f;
    const uint32_t innerSpaces = countInnerSpaces(paragraph, line);
    const bool justify = options.align == ETextAlignment::kJustify && options.maxWidth > 0.0f && !line.lastOfParagraph &&
                         !line.ellipsis && innerSpaces > 0;
    if (justify) {
        spaceExtra = std::max(0.0f, (options.maxWidth - geometry.width) / static_cast<float>(innerSpaces));
    }
    const float width = justify ? std::max(geometry.width, options.maxWidth) : geometry.width;
    const float shift = alignShift(options.align, boxWidth, width);
    textLine.x = shift;
    textLine.width = width;

    uint32_t contentEnd = line.end;
    while (contentEnd > line.first && paragraph.clusters[contentEnd - 1].space) {
        --contentEnd;
    }
    float pen = rtl ? shift - geometry.trailing : shift;
    for (const VisualCluster_t& visual : visualOrder(paragraph, ref.offset, line, ellipsis)) {
        const Cluster_t& cluster = *visual.cluster;
        const uint32_t byteStart = visual.ellipsis ? textLine.byteEnd : ref.offset + cluster.start;
        const uint32_t byteEnd = visual.ellipsis ? textLine.byteEnd : ref.offset + cluster.end;
        const float x0 = pen;
        for (uint32_t g = cluster.firstGlyph; g < cluster.firstGlyph + cluster.glyphCount; ++g) {
            const Glyph_t& glyph = visual.paragraph->glyphs[g];
            out.glyphs.push_back({glyph.font, glyph.glyph, pen + glyph.offsetX * size, glyph.offsetY * size, pen,
                                  glyph.advance * size, byteStart, byteEnd, lineIndex, visual.level});
            pen += glyph.advance * size;
        }
        if (visual.ellipsis) {
            continue;
        }
        const auto clusterIndex = static_cast<uint32_t>(&cluster - paragraph.clusters.data());
        if (justify && cluster.space && clusterIndex < contentEnd) {
            pen += spaceExtra;
        }
        out.layout.clusters.push_back({byteStart, byteEnd, x0, pen, lineIndex, (visual.level & 1) != 0});
    }
}

}  // namespace

LaidOut_t layoutParagraphs(std::span<const ParagraphRef_t> paragraphs, const Paragraph_t& ellipsis, const LayoutOptions_t& options,
                           const LineMetrics_t& metrics, uint32_t textLength) {
    LaidOut_t out;
    TextLayout_t& layout = out.layout;
    layout.textLength = textLength;
    const float size = options.shape.size;
    const float ellipsisWidth = fullWidth(ellipsis, size);

    std::vector<LineRange_t> lines;
    for (std::size_t p = 0; p < paragraphs.size(); ++p) {
        breakParagraph(*paragraphs[p].paragraph, p, options, lines);
    }
    if (options.maxLines > 0 && lines.size() > options.maxLines) {
        lines.resize(options.maxLines);
        layout.truncated = true;
        if (options.ellipsis) {
            cutForEllipsis(*paragraphs[lines.back().paragraph].paragraph, lines.back(), ellipsisWidth, options);
        }
    }
    if (options.ellipsis && options.maxWidth > 0.0f && options.wrap == ETextWrap::kNone) {
        for (LineRange_t& line : lines) {
            const Paragraph_t& paragraph = *paragraphs[line.paragraph].paragraph;
            if (!line.ellipsis && contentWidth(paragraph, line.first, line.end, size) > options.maxWidth) {
                cutForEllipsis(paragraph, line, ellipsisWidth, options);
                layout.truncated = true;
            }
        }
    }

    // Byte ranges, vertical placement and the alignment box.
    float boxWidth = options.maxWidth;
    const float half = (metrics.lineHeight - (metrics.ascent - metrics.descent)) * 0.5f;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const LineRange_t& line = lines[i];
        const ParagraphRef_t& ref = paragraphs[line.paragraph];
        const Paragraph_t& paragraph = *ref.paragraph;
        TextLine_t textLine;
        textLine.byteStart = line.first < paragraph.clusters.size() ? ref.offset + paragraph.clusters[line.first].start : ref.offset;
        textLine.byteEnd = line.end > line.first ? ref.offset + paragraph.clusters[line.end - 1].end : textLine.byteStart;
        textLine.y = static_cast<float>(i) * metrics.lineHeight;
        textLine.height = metrics.lineHeight;
        textLine.baseline = textLine.y + half + metrics.ascent;
        textLine.rtl = (paragraph.baseLevel & 1) != 0;
        textLine.ellipsis = line.ellipsis;
        layout.lines.push_back(textLine);
        if (options.maxWidth <= 0.0f) {
            boxWidth = std::max(boxWidth, measureLine(paragraph, line, ellipsisWidth, size).width);
        }
    }

    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto firstCluster = static_cast<uint32_t>(layout.clusters.size());
        placeLine(paragraphs[lines[i].paragraph], lines[i], ellipsis, options, boxWidth, static_cast<uint32_t>(i), out);
        TextLine_t& textLine = layout.lines[i];
        textLine.firstCluster = firstCluster;
        textLine.clusterCount = static_cast<uint32_t>(layout.clusters.size()) - firstCluster;
        // Logical order inside the line (lines themselves are already in byte order).
        std::sort(layout.clusters.begin() + firstCluster, layout.clusters.end(),
                  [](const TextCluster_t& a, const TextCluster_t& b) { return a.byteStart < b.byteStart; });
        layout.width = std::max(layout.width, textLine.width);
    }
    layout.height = static_cast<float>(lines.size()) * metrics.lineHeight;
    return out;
}

// --- caret geometry ---

namespace {

std::span<const TextCluster_t> clustersOf(const TextLayout_t& layout, const TextLine_t& line) {
    return std::span<const TextCluster_t>{layout.clusters}.subspan(line.firstCluster, line.clusterCount);
}

// The last line that starts at or before byteIndex.
uint32_t lineOfByte(const TextLayout_t& layout, uint32_t byteIndex) {
    uint32_t result = 0;
    for (uint32_t i = 0; i < layout.lines.size(); ++i) {
        if (layout.lines[i].byteStart <= byteIndex) {
            result = i;
        }
    }
    return result;
}

}  // namespace

TextCaret_t caret(const TextLayout_t& layout, uint32_t byteIndex) {
    if (layout.lines.empty()) {
        return {};
    }
    const uint32_t index = lineOfByte(layout, byteIndex);
    const TextLine_t& line = layout.lines[index];
    TextCaret_t result{line.rtl ? line.x + line.width : line.x, line.y, line.height, index};
    const std::span<const TextCluster_t> clusters = clustersOf(layout, line);
    if (clusters.empty()) {
        return result;
    }
    for (const TextCluster_t& cluster : clusters) {
        if (cluster.byteStart <= byteIndex && byteIndex < cluster.byteEnd) {
            result.x = cluster.rtl ? cluster.x1 : cluster.x0;
            return result;
        }
    }
    // Past the line's last cluster (the end of a paragraph, or text cut away): after it.
    const TextCluster_t& last = clusters.back();
    result.x = last.rtl ? last.x0 : last.x1;
    return result;
}

uint32_t hitTest(const TextLayout_t& layout, glm::vec2 point) {
    if (layout.lines.empty()) {
        return 0;
    }
    std::size_t index = layout.lines.size() - 1;
    for (std::size_t i = 0; i < layout.lines.size(); ++i) {
        if (point.y < layout.lines[i].y + layout.lines[i].height) {
            index = i;
            break;
        }
    }
    const TextLine_t& line = layout.lines[index];
    const std::span<const TextCluster_t> clusters = clustersOf(layout, line);
    if (clusters.empty()) {
        return line.byteStart;
    }
    const TextCluster_t* leftmost = &clusters.front();
    const TextCluster_t* rightmost = &clusters.front();
    for (const TextCluster_t& cluster : clusters) {
        if (point.x >= cluster.x0 && point.x < cluster.x1) {
            const bool leftHalf = point.x < (cluster.x0 + cluster.x1) * 0.5f;
            return leftHalf != cluster.rtl ? cluster.byteStart : cluster.byteEnd;
        }
        leftmost = cluster.x0 < leftmost->x0 ? &cluster : leftmost;
        rightmost = cluster.x1 > rightmost->x1 ? &cluster : rightmost;
    }
    if (point.x < leftmost->x0) {
        return leftmost->rtl ? leftmost->byteEnd : leftmost->byteStart;
    }
    return rightmost->rtl ? rightmost->byteStart : rightmost->byteEnd;
}

std::vector<TextRect_t> selectionRects(const TextLayout_t& layout, uint32_t byteStart, uint32_t byteEnd) {
    struct Piece_t {
        uint32_t line;
        TextRect_t rect;
    };
    std::vector<Piece_t> pieces;
    for (const TextCluster_t& cluster : layout.clusters) {
        if (cluster.byteEnd > byteStart && cluster.byteStart < byteEnd && cluster.line < layout.lines.size()) {
            const TextLine_t& line = layout.lines[cluster.line];
            pieces.push_back({cluster.line, {cluster.x0, line.y, cluster.x1 - cluster.x0, line.height}});
        }
    }
    std::ranges::sort(pieces, [](const Piece_t& a, const Piece_t& b) { return a.line != b.line ? a.line < b.line : a.rect.x < b.rect.x; });
    std::vector<TextRect_t> result;
    uint32_t lastLine = 0;
    for (const Piece_t& piece : pieces) {
        TextRect_t* last = result.empty() ? nullptr : &result.back();
        if (last != nullptr && lastLine == piece.line && piece.rect.x <= last->x + last->width + 0.01f) {
            last->width = std::max(last->width, piece.rect.x + piece.rect.width - last->x);
        } else {
            result.push_back(piece.rect);
            lastLine = piece.line;
        }
    }
    return result;
}

namespace {

template <typename Visit>
void forEachStop(const TextLayout_t& layout, Visit&& visit) {
    for (const TextCluster_t& cluster : layout.clusters) {
        visit(cluster.byteStart);
        visit(cluster.byteEnd);
    }
    for (const TextLine_t& line : layout.lines) {
        visit(line.byteStart);
    }
    visit(layout.textLength);
}

}  // namespace

uint32_t nextCaretStop(const TextLayout_t& layout, uint32_t byteIndex) {
    if (byteIndex >= layout.textLength) {
        return layout.textLength;
    }
    uint32_t best = layout.textLength;
    forEachStop(layout, [&](uint32_t stop) {
        if (stop > byteIndex && stop < best) {
            best = stop;
        }
    });
    return best;
}

uint32_t previousCaretStop(const TextLayout_t& layout, uint32_t byteIndex) {
    uint32_t best = 0;
    forEachStop(layout, [&](uint32_t stop) {
        if (stop < byteIndex && stop > best) {
            best = stop;
        }
    });
    return best;
}

}  // namespace zigzag::text
