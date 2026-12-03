#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

namespace zigzag {

class IVars;

// text.dll: fonts and text for every other module (gui, render2d, world-space text in render, debug tools).
// No GPU and no window: it returns positioned glyph quads and one-channel atlas pages; the caller draws them
// (draw2d: EDraw2DMode::kAlpha for a kBitmap page, kSdf for a kSdf page).
//
// What it gives:
//   fonts      loadFont(bytes) / loadFontFile(path through files.dll), metrics, families with fallback
//   shape      utf8 -> glyph runs in visual order (HarfBuzz shaping, SheenBidi for right-to-left text)
//   layout     utf8 -> lines of glyph quads (wrapping, alignment, ellipsis, max lines) + caret geometry
//   atlas      the glyphs the quads point to: pages of one-channel pixels with a dirty rectangle each
//
// Coordinates: pixels, origin at the top-left of the text box, +x right, +y down. Byte indices always count bytes
// of the utf8 string that was passed in. Invalid utf8 bytes are shaped as U+FFFD, one byte each.
//
// Threads: every call is for the main thread, EXCEPT caret(), hitTest(), selectionRects(), nextCaretStop() and
// previousCaretStop(): they only read the TextLayout_t they are given and are safe from any thread.
// shape() / layout() / measure() rasterize the glyphs they need inside the call (on the thread pool when there
// are many), so the quads they return are usable at once. Results are deterministic.

using FontId_t = uint32_t;    // 0 is invalid
using FamilyId_t = uint32_t;  // 0 is invalid

inline constexpr FontId_t kNoFont = 0;
inline constexpr FamilyId_t kNoFamily = 0;

// How the glyphs of a font are rasterized, chosen per font. A page holds one kind only.
enum class EGlyphRaster : uint8_t {
    kBitmap,  // coverage at the exact pixel size asked for (sharpest for UI text at a fixed size)
    kSdf,     // signed distance field at one size (text_sdf_size), scaled to any size (world text, zooming)
};

enum class ETextDirection : uint8_t {
    kAuto,  // from the first strong character of each paragraph (left-to-right when there is none)
    kLtr,
    kRtl,
};

enum class ETextWrap : uint8_t {
    kNone,       // one line per paragraph ('\n' still breaks)
    kWord,       // at spaces, after '-', around CJK ideographs; a word longer than the width breaks anywhere
    kCharacter,  // between any two clusters
};

enum class ETextAlignment : uint8_t {
    kLeft,
    kCenter,
    kRight,
    kJustify,  // stretches the spaces of every wrapped line; the last line of a paragraph stays left
};

struct TextRect_t {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct FontDesc_t {
    uint32_t faceIndex = 0;  // for collections (.ttc); 0 for a plain .ttf / .otf
    EGlyphRaster raster = EGlyphRaster::kBitmap;
};

// In font units; pixels = units * sizePx / unitsPerEm (fontUnitsToPixels).
struct FontMetrics_t {
    uint32_t unitsPerEm = 0;
    int32_t ascent = 0;      // above the baseline, positive
    int32_t descent = 0;     // below the baseline, negative
    int32_t lineGap = 0;
    int32_t lineHeight = 0;  // ascent - descent + lineGap
    uint32_t glyphCount = 0;
    std::string familyName;  // "DejaVu Sans"
    std::string styleName;   // "Book"
    EGlyphRaster raster = EGlyphRaster::kBitmap;
};

[[nodiscard]] inline float fontUnitsToPixels(const FontMetrics_t& metrics, float units, float sizePx) {
    return metrics.unitsPerEm == 0 ? 0.0f : units * sizePx / static_cast<float>(metrics.unitsPerEm);
}

struct ShapeOptions_t {
    float size = 16.0f;  // pixels per em
    ETextDirection direction = ETextDirection::kAuto;
    std::string language;               // BCP 47: "tr", "ar", "en"; "" = none (the font's default rules)
    std::vector<std::string> features;  // HarfBuzz feature strings: "-liga", "kern=0", "+smcp", "ss01"
};

// --- shape() ---

struct ShapedGlyph_t {
    FontId_t font = kNoFont;  // the family member that drew it (fallback)
    uint32_t glyph = 0;       // glyph index inside that font; 0 = .notdef (no font of the family has it)
    uint32_t byteIndex = 0;   // start of the cluster it belongs to
    float x = 0.0f;           // pen position + offset, from the start of the text (pixels)
    float y = 0.0f;           // offset from the baseline, +y down
    float advance = 0.0f;     // pen movement after it
};

// Glyphs of one font, one direction and one script, in visual order (left to right on screen).
struct GlyphRun_t {
    FontId_t font = kNoFont;
    uint32_t byteStart = 0;  // [byteStart, byteEnd) of the utf8
    uint32_t byteEnd = 0;
    uint8_t level = 0;  // bidi embedding level; odd = right-to-left
    bool rtl = false;
    float x = 0.0f;        // left edge, from the start of the text
    float advance = 0.0f;  // width
    std::vector<ShapedGlyph_t> glyphs;
};

// One line, no wrapping ('\n' is shaped like any other character). Runs in visual order.
struct ShapeResult_t {
    std::vector<GlyphRun_t> runs;
    float advance = 0.0f;  // total width
    float ascent = 0.0f;   // of the family's first font at this size (pixels, positive)
    float descent = 0.0f;  // (pixels, negative)
};

// --- layout() ---

struct LayoutOptions_t {
    ShapeOptions_t shape;
    float maxWidth = 0.0f;  // 0 = no limit (no wrapping, no ellipsis by width)
    ETextWrap wrap = ETextWrap::kWord;
    ETextAlignment align = ETextAlignment::kLeft;  // inside maxWidth, or inside the widest line when maxWidth is 0
    // When text is cut (by maxLines, or a kNone line wider than maxWidth) the last line ends in "…".
    bool ellipsis = false;
    float lineHeight = 0.0f;  // pixels from one line to the next; 0 = the first font's lineHeight at this size
    uint32_t maxLines = 0;    // 0 = no limit
};

// One glyph to draw: a rectangle of an atlas page.
struct GlyphQuad_t {
    TextRect_t rect;         // pixels, relative to the text origin (top-left, +y down)
    TextRect_t uv;           // in the page, 0..1, (x, y) = top-left
    uint32_t page = 0;       // index into atlasPages()
    uint32_t byteIndex = 0;  // start of the cluster the glyph came from (colour spans, per-letter effects)
    FontId_t font = kNoFont;
    uint32_t glyph = 0;
};

// The smallest piece a caret can stand before or after: one HarfBuzz cluster (a grapheme with its combining
// marks; a ligature such as "fi" is one cluster too).
struct TextCluster_t {
    uint32_t byteStart = 0;  // [byteStart, byteEnd)
    uint32_t byteEnd = 0;
    float x0 = 0.0f;  // left and right edge on screen
    float x1 = 0.0f;
    uint32_t line = 0;
    bool rtl = false;  // its run is right-to-left: the caret before it stands at x1
};

struct TextLine_t {
    uint32_t byteStart = 0;  // [byteStart, byteEnd): the text of this line, trailing spaces included, '\n' not
    uint32_t byteEnd = 0;
    float x = 0.0f;  // left edge of the content after alignment
    float y = 0.0f;  // top
    float width = 0.0f;  // content width without trailing spaces
    float height = 0.0f;
    float baseline = 0.0f;  // y of the baseline
    uint32_t firstQuad = 0;
    uint32_t quadCount = 0;
    uint32_t firstCluster = 0;
    uint32_t clusterCount = 0;
    bool rtl = false;        // the paragraph's base direction
    bool ellipsis = false;   // this line was cut and ends in "…"
};

struct TextLayout_t {
    std::vector<GlyphQuad_t> quads;       // line by line; glyphs without pixels (spaces) have none
    std::vector<TextLine_t> lines;
    std::vector<TextCluster_t> clusters;  // in logical (byte) order, the ellipsis not included
    float width = 0.0f;   // the widest line
    float height = 0.0f;  // lines * line height
    uint32_t textLength = 0;  // bytes of the utf8 that was laid out
    bool truncated = false;   // maxLines or the ellipsis dropped text
};

struct TextSize_t {
    float width = 0.0f;
    float height = 0.0f;
    uint32_t lines = 0;
};

// Where a caret is drawn: a vertical line from (x, y) down by height.
struct TextCaret_t {
    float x = 0.0f;
    float y = 0.0f;
    float height = 0.0f;
    uint32_t line = 0;
};

// --- atlas ---

// One page of the glyph atlas: width * height bytes, one channel, rows top to bottom (draw2d EDraw2DFormat::kR8).
// Several drawers share one atlas (gui, render2d, render), so nobody "clears" it: each drawer remembers the version
// of a page it last uploaded and asks changedRows(page, thatVersion) for what to upload now.
struct TextAtlasPage_t {
    uint32_t width = 0;
    uint32_t height = 0;
    EGlyphRaster raster = EGlyphRaster::kBitmap;  // draw2d: kBitmap -> EDraw2DMode::kAlpha, kSdf -> kSdf
    float sdfSpread = 0.0f;  // kSdf: distance in page pixels that maps to the full 0..255 range; 128 = the edge
    std::span<const std::byte> pixels;
    uint32_t version = 0;  // goes up with every change of the pixels; never 0 and never reused
};

// Whole rows of a page (x == 0, width == page width): one contiguous range of its pixels. height 0: nothing.
struct TextAtlasRows_t {
    uint32_t y = 0;
    uint32_t height = 0;
};

[[nodiscard]] inline std::span<const std::byte> rowPixels(const TextAtlasPage_t& page, TextAtlasRows_t rows) {
    return page.pixels.subspan(static_cast<std::size_t>(rows.y) * page.width, static_cast<std::size_t>(rows.height) * page.width);
}

struct TextStats_t {
    uint32_t fonts = 0;
    uint32_t families = 0;
    uint32_t glyphsCached = 0;      // glyphs in the atlas
    uint32_t glyphsRasterized = 0;  // since the module started
    uint32_t pages = 0;
    uint32_t atlasGeneration = 0;   // goes up with every clearAtlas(): drop the textures made for older pages
    uint32_t shapeCacheEntries = 0;
    uint64_t shapeCacheHits = 0;
    uint64_t shapeCacheMisses = 0;
};

class IText {
public:
    virtual ~IText() = default;

    // --- variables: text_atlas_page_size (int, default 1024: side of a new page), text_sdf_size (int, default 48:
    // pixel size SDF glyphs are rasterized at), text_sdf_spread (int, default 8), text_shape_cache (int, default
    // 4096: shaped paragraphs kept). nullptr: back to the defaults. Changes apply to pages / glyphs made later. ---
    virtual void bindVars(IVars* vars) = 0;

    // --- fonts. The bytes are copied. kNoFont on error (lastError() says why). Fonts live until the module exits ---
    [[nodiscard]] virtual FontId_t loadFont(std::span<const uint8_t> bytes, const FontDesc_t& desc = {}) = 0;
    // A path through files.dll ("fonts/DejaVuSans.ttf").
    [[nodiscard]] virtual FontId_t loadFontFile(std::string_view path, const FontDesc_t& desc = {}) = 0;
    [[nodiscard]] virtual std::optional<FontMetrics_t> metrics(FontId_t font) const = 0;
    [[nodiscard]] virtual bool hasGlyph(FontId_t font, char32_t codepoint) const = 0;
    // Fallback chain: each character takes the first font that has it (combining marks follow their base).
    // The first font gives the line metrics. kNoFamily when empty or a font is unknown.
    [[nodiscard]] virtual FamilyId_t createFamily(std::span<const FontId_t> fonts) = 0;
    [[nodiscard]] virtual const std::string& lastError() const = 0;

    // --- text. Shaping results are cached (key: family, text, direction, language, features; not the size) ---
    [[nodiscard]] virtual ShapeResult_t shape(FamilyId_t family, std::string_view utf8, const ShapeOptions_t& options) = 0;
    [[nodiscard]] virtual TextLayout_t layout(FamilyId_t family, std::string_view utf8, const LayoutOptions_t& options) = 0;
    // The size layout() would give, without rasterizing anything.
    [[nodiscard]] virtual TextSize_t measure(FamilyId_t family, std::string_view utf8, const LayoutOptions_t& options) = 0;

    // --- caret and selection (any thread: they only read the layout) ---
    // The caret before the cluster at byteIndex (inside a cluster: its start). At a soft line break the caret
    // stands at the start of the next line; past the end of a line, after its last cluster.
    [[nodiscard]] virtual TextCaret_t caret(const TextLayout_t& layout, uint32_t byteIndex) const = 0;
    // The byte index of the caret stop nearest to a point (pixels, layout space).
    [[nodiscard]] virtual uint32_t hitTest(const TextLayout_t& layout, glm::vec2 point) const = 0;
    // Rectangles covering the clusters of [byteStart, byteEnd), merged per line (several when bidi splits it).
    [[nodiscard]] virtual std::vector<TextRect_t> selectionRects(const TextLayout_t& layout, uint32_t byteStart,
                                                                 uint32_t byteEnd) const = 0;
    // Logical caret movement by one cluster (arrow keys): the next / previous cluster boundary or line start.
    // Stays put at the ends (textLength / 0).
    [[nodiscard]] virtual uint32_t nextCaretStop(const TextLayout_t& layout, uint32_t byteIndex) const = 0;
    [[nodiscard]] virtual uint32_t previousCaretStop(const TextLayout_t& layout, uint32_t byteIndex) const = 0;

    // --- glyph atlas ---
    // Every page, in index order (GlyphQuad_t::page). Pages only get added; a page's size never changes. The spans
    // stay valid until the next shape() / layout() / clearAtlas().
    [[nodiscard]] virtual std::vector<TextAtlasPage_t> atlasPages() const = 0;
    // The rows of a page written after sinceVersion (a TextAtlasPage_t::version the caller saw; 0: never seen, the
    // whole page). Upload them, then remember the page's current version.
    [[nodiscard]] virtual TextAtlasRows_t changedRows(uint32_t page, uint32_t sinceVersion) const = 0;
    // Drops every glyph and page (the atlas starts again empty). Quads made before are invalid afterwards.
    virtual void clearAtlas() = 0;

    [[nodiscard]] virtual TextStats_t stats() const = 0;
};

inline constexpr char kTextInterface[] = "Text001";

}  // namespace zigzag
