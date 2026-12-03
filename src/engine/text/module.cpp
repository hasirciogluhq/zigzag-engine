#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_files.hpp"
#include "engine/interface/i_log.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/i_threads.hpp"
#include "engine/interface/i_vars.hpp"
#include "engine/text/api.hpp"
#include "engine/text/shaping.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H

namespace zigzag {
namespace {

constexpr int kDefaultPageSize = 1024;
constexpr int kDefaultSdfSize = 48;
constexpr int kDefaultSdfSpread = 8;
constexpr int kDefaultShapeCache = 4096;
constexpr std::size_t kParallelGlyphs = 32;  // fewer missing glyphs are rasterized on the calling thread
constexpr std::size_t kGlyphsPerJob = 16;
constexpr uint32_t kPadding = 1;             // empty pixels right of and below every glyph
constexpr uint32_t kMaxFonts = 0xFFFF;       // a font id fits 16 bits of the glyph key

struct Font_t {
    std::vector<uint8_t> bytes;  // FreeType and HarfBuzz read these; they live as long as the font
    FT_Face face = nullptr;
    hb_font_t* hb = nullptr;
    FontDesc_t desc;
    FontMetrics_t metrics;

    Font_t() = default;
    Font_t(const Font_t&) = delete;
    Font_t& operator=(const Font_t&) = delete;
    ~Font_t() {
        if (hb != nullptr) hb_font_destroy(hb);
        if (face != nullptr) FT_Done_Face(face);
    }
};

// What to rasterize: sizeKey is size * 64 for bitmap glyphs, 0 for SDF glyphs (they have one size).
struct GlyphKey_t {
    FontId_t font = kNoFont;
    uint32_t glyph = 0;
    uint32_t sizeKey = 0;
};

uint64_t packKey(const GlyphKey_t& key) {
    return (static_cast<uint64_t>(key.font) << 48) | (static_cast<uint64_t>(key.glyph & 0xFFFF) << 32) | key.sizeKey;
}

struct GlyphBitmap_t {
    uint32_t width = 0;
    uint32_t height = 0;
    float left = 0.0f;  // from the pen to the bitmap's left edge (raster pixels)
    float top = 0.0f;   // from the baseline up to the bitmap's top edge
    std::vector<std::byte> pixels;
};

struct RasterJob_t {
    GlyphKey_t key;
    float size = 0.0f;
    bool sdf = false;
    GlyphBitmap_t result;
};

// Where a glyph sits in the atlas.
struct Slot_t {
    bool empty = true;  // no pixels (a space): no quad
    uint32_t page = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    float left = 0.0f;
    float top = 0.0f;
    float rasterSize = 0.0f;  // the pixel size it was rasterized at
};

struct Shelf_t {
    uint32_t y = 0;
    uint32_t height = 0;
    uint32_t x = 0;  // next free column
};

struct Page_t {
    uint32_t width = 0;
    uint32_t height = 0;
    EGlyphRaster raster = EGlyphRaster::kBitmap;
    float spread = 0.0f;
    std::vector<std::byte> pixels;
    std::vector<Shelf_t> shelves;
    uint32_t nextY = 0;
    // Rows [begin, end) written at a version, oldest first: what changedRows() answers from.
    struct Change_t {
        uint32_t version = 0;
        uint32_t begin = 0;
        uint32_t end = 0;
    };
    std::vector<Change_t> changes;
    uint32_t created = 0;  // the atlas version the page was made at
    uint32_t version = 0;
};

inline constexpr std::size_t kMaxPageChanges = 64;

// Remembers a write. When the list is full the older half becomes one entry (a superset: never loses rows).
void recordChange(Page_t& page, uint32_t begin, uint32_t end) {
    page.changes.push_back({page.version, begin, end});
    if (page.changes.size() <= kMaxPageChanges) {
        return;
    }
    const std::size_t half = page.changes.size() / 2;
    Page_t::Change_t merged = page.changes[half - 1];
    for (std::size_t i = 0; i + 1 < half; ++i) {
        merged.begin = std::min(merged.begin, page.changes[i].begin);
        merged.end = std::max(merged.end, page.changes[i].end);
    }
    page.changes.erase(page.changes.begin(), page.changes.begin() + static_cast<std::ptrdiff_t>(half));
    page.changes.insert(page.changes.begin(), merged);
}

void setSpread(FT_Library library, int spread) {
    FT_Int value = spread;
    FT_Property_Set(library, "sdf", "spread", &value);
    FT_Property_Set(library, "bsdf", "spread", &value);
}

// One glyph at one size. Empty bitmap: nothing to draw (or FreeType failed).
GlyphBitmap_t rasterize(FT_Face face, uint32_t glyph, float size, bool sdf) {
    GlyphBitmap_t bitmap;
    if (FT_Set_Char_Size(face, 0, static_cast<FT_F26Dot6>(std::lround(size * 64.0f)), 72, 72) != 0 ||
        FT_Load_Glyph(face, glyph, sdf ? FT_LOAD_NO_HINTING : FT_LOAD_TARGET_LIGHT) != 0 ||
        FT_Render_Glyph(face->glyph, sdf ? FT_RENDER_MODE_SDF : FT_RENDER_MODE_NORMAL) != 0) {
        return bitmap;
    }
    const FT_Bitmap& source = face->glyph->bitmap;
    if (source.pixel_mode != FT_PIXEL_MODE_GRAY || source.width == 0 || source.rows == 0) {
        return bitmap;
    }
    bitmap.width = source.width;
    bitmap.height = source.rows;
    bitmap.left = static_cast<float>(face->glyph->bitmap_left);
    bitmap.top = static_cast<float>(face->glyph->bitmap_top);
    bitmap.pixels.resize(static_cast<std::size_t>(bitmap.width) * bitmap.height);
    const auto pitch = static_cast<std::size_t>(std::abs(source.pitch));
    for (uint32_t y = 0; y < bitmap.height; ++y) {
        const auto* row = reinterpret_cast<const std::byte*>(source.buffer + y * pitch);
        std::copy_n(row, bitmap.width, bitmap.pixels.begin() + static_cast<std::ptrdiff_t>(y * bitmap.width));
    }
    return bitmap;
}

std::optional<std::pair<uint32_t, uint32_t>> allocate(Page_t& page, uint32_t width, uint32_t height) {
    const uint32_t w = width + kPadding;
    const uint32_t h = height + kPadding;
    for (Shelf_t& shelf : page.shelves) {
        if (h <= shelf.height && shelf.height <= h + h / 2 + 2 && shelf.x + w <= page.width) {
            const uint32_t x = shelf.x;
            shelf.x += w;
            return std::pair{x, shelf.y};
        }
    }
    if (w > page.width || page.nextY + h > page.height) {
        return std::nullopt;
    }
    page.shelves.push_back({page.nextY, h, w});
    page.nextY += h;
    return std::pair{0u, page.shelves.back().y};
}

// Interface: IText (Text001).
class CText final : public IText {
public:
    CText() {
        if (FT_Init_FreeType(&m_library) != 0) {
            m_library = nullptr;
            ZIGZAG_LOG_ERROR("text", "FreeType failed to start");
        }
    }

    ~CText() override {
        m_fonts.clear();  // faces before the library
        if (m_library != nullptr) FT_Done_FreeType(m_library);
    }

    CText(const CText&) = delete;
    CText& operator=(const CText&) = delete;

    void bindVars(IVars* vars) override {
        m_vars = vars;
        if (vars == nullptr) {
            return;
        }
        defineInt("text_atlas_page_size", "side in pixels of a new glyph atlas page", kDefaultPageSize, 64, 8192);
        defineInt("text_sdf_size", "pixel size SDF glyphs are rasterized at", kDefaultSdfSize, 8, 256);
        defineInt("text_sdf_spread", "SDF distance range in atlas pixels", kDefaultSdfSpread, 2, 32);
        defineInt("text_shape_cache", "shaped paragraphs kept (the cache empties when full)", kDefaultShapeCache, 0, 1 << 20);
    }

    // --- fonts ---

    FontId_t loadFont(std::span<const uint8_t> bytes, const FontDesc_t& desc) override {
        if (m_library == nullptr || bytes.empty() || m_fonts.size() >= kMaxFonts) {
            return fail("cannot load font: no FreeType, no bytes or too many fonts");
        }
        auto font = std::make_unique<Font_t>();
        font->bytes.assign(bytes.begin(), bytes.end());
        font->desc = desc;
        if (FT_New_Memory_Face(m_library, font->bytes.data(), static_cast<FT_Long>(font->bytes.size()),
                               static_cast<FT_Long>(desc.faceIndex), &font->face) != 0) {
            font->face = nullptr;
            return fail("cannot load font: FreeType does not read it");
        }
        if (!FT_IS_SCALABLE(font->face)) {
            return fail("cannot load font: only scalable (outline) fonts are supported");
        }
        hb_blob_t* blob = hb_blob_create(reinterpret_cast<const char*>(font->bytes.data()), static_cast<unsigned>(font->bytes.size()),
                                         HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        hb_face_t* face = hb_face_create(blob, desc.faceIndex);
        hb_blob_destroy(blob);
        font->hb = hb_font_create(face);
        hb_face_destroy(face);
        const FT_Face ft = font->face;
        hb_font_set_scale(font->hb, ft->units_per_EM, ft->units_per_EM);

        FontMetrics_t& metrics = font->metrics;
        metrics.unitsPerEm = ft->units_per_EM;
        metrics.ascent = ft->ascender;
        metrics.descent = ft->descender;
        metrics.lineHeight = ft->height;
        metrics.lineGap = ft->height - (ft->ascender - ft->descender);
        metrics.glyphCount = static_cast<uint32_t>(ft->num_glyphs);
        metrics.familyName = ft->family_name != nullptr ? ft->family_name : "";
        metrics.styleName = ft->style_name != nullptr ? ft->style_name : "";
        metrics.raster = desc.raster;
        m_fonts.push_back(std::move(font));
        return static_cast<FontId_t>(m_fonts.size());
    }

    FontId_t loadFontFile(std::string_view path, const FontDesc_t& desc) override {
        ReadResult_t bytes = files::read(path);
        if (!bytes) {
            return fail("cannot load font " + std::string{path} + ": " + bytes.error());
        }
        return loadFont(*bytes, desc);
    }

    std::optional<FontMetrics_t> metrics(FontId_t font) const override {
        const Font_t* found = fontOf(font);
        return found != nullptr ? std::optional{found->metrics} : std::nullopt;
    }

    bool hasGlyph(FontId_t font, char32_t codepoint) const override {
        const Font_t* found = fontOf(font);
        return found != nullptr && FT_Get_Char_Index(found->face, codepoint) != 0;
    }

    FamilyId_t createFamily(std::span<const FontId_t> fonts) override {
        if (fonts.empty() || std::ranges::any_of(fonts, [this](FontId_t id) { return fontOf(id) == nullptr; })) {
            m_lastError = "cannot create family: empty or an unknown font";
            return kNoFamily;
        }
        m_families.emplace_back(fonts.begin(), fonts.end());
        return static_cast<FamilyId_t>(m_families.size());
    }

    const std::string& lastError() const override {
        return m_lastError;
    }

    // --- text ---

    ShapeResult_t shape(FamilyId_t family, std::string_view utf8, const ShapeOptions_t& options) override {
        LayoutOptions_t layoutOptions;
        layoutOptions.shape = options;
        layoutOptions.wrap = ETextWrap::kNone;
        const std::optional<text::LaidOut_t> laidOut = build(family, utf8, layoutOptions, false);
        if (!laidOut) {
            return {};
        }
        ShapeResult_t result;
        const text::LineMetrics_t lineMetrics = lineMetricsOf(family, layoutOptions);
        result.ascent = lineMetrics.ascent;
        result.descent = lineMetrics.descent;
        float minPen = 0.0f;
        for (const text::PlacedGlyph_t& glyph : laidOut->glyphs) {
            minPen = std::min(minPen, glyph.pen);  // right-to-left text may hang trailing spaces left of 0
        }
        for (const text::PlacedGlyph_t& glyph : laidOut->glyphs) {
            if (result.runs.empty() || result.runs.back().font != glyph.font || result.runs.back().level != glyph.level) {
                GlyphRun_t run;
                run.font = glyph.font;
                run.level = glyph.level;
                run.rtl = (glyph.level & 1) != 0;
                run.x = glyph.pen - minPen;
                run.byteStart = glyph.byteStart;
                run.byteEnd = glyph.byteEnd;
                result.runs.push_back(run);
            }
            GlyphRun_t& run = result.runs.back();
            run.byteStart = std::min(run.byteStart, glyph.byteStart);
            run.byteEnd = std::max(run.byteEnd, glyph.byteEnd);
            run.advance += glyph.advance;
            run.glyphs.push_back({glyph.font, glyph.glyph, glyph.byteStart, glyph.x - minPen, glyph.offsetY, glyph.advance});
            result.advance += glyph.advance;
        }
        return result;
    }

    TextLayout_t layout(FamilyId_t family, std::string_view utf8, const LayoutOptions_t& options) override {
        std::optional<text::LaidOut_t> laidOut = build(family, utf8, options, true);
        if (!laidOut) {
            return {};
        }
        ensureGlyphs(laidOut->glyphs, options.shape.size);
        makeQuads(*laidOut, options.shape.size);
        return std::move(laidOut->layout);
    }

    TextSize_t measure(FamilyId_t family, std::string_view utf8, const LayoutOptions_t& options) override {
        const std::optional<text::LaidOut_t> laidOut = build(family, utf8, options, true);
        if (!laidOut) {
            return {};
        }
        return {laidOut->layout.width, laidOut->layout.height, static_cast<uint32_t>(laidOut->layout.lines.size())};
    }

    // --- caret and selection ---

    TextCaret_t caret(const TextLayout_t& layout, uint32_t byteIndex) const override {
        return text::caret(layout, byteIndex);
    }

    uint32_t hitTest(const TextLayout_t& layout, glm::vec2 point) const override {
        return text::hitTest(layout, point);
    }

    std::vector<TextRect_t> selectionRects(const TextLayout_t& layout, uint32_t byteStart, uint32_t byteEnd) const override {
        return text::selectionRects(layout, byteStart, byteEnd);
    }

    uint32_t nextCaretStop(const TextLayout_t& layout, uint32_t byteIndex) const override {
        return text::nextCaretStop(layout, byteIndex);
    }

    uint32_t previousCaretStop(const TextLayout_t& layout, uint32_t byteIndex) const override {
        return text::previousCaretStop(layout, byteIndex);
    }

    // --- atlas ---

    std::vector<TextAtlasPage_t> atlasPages() const override {
        std::vector<TextAtlasPage_t> result;
        for (const Page_t& page : m_pages) {
            TextAtlasPage_t view;
            view.width = page.width;
            view.height = page.height;
            view.raster = page.raster;
            view.sdfSpread = page.spread;
            view.pixels = page.pixels;
            view.version = page.version;
            result.push_back(view);
        }
        return result;
    }

    TextAtlasRows_t changedRows(uint32_t pageIndex, uint32_t sinceVersion) const override {
        if (pageIndex >= m_pages.size()) {
            return {};
        }
        const Page_t& page = m_pages[pageIndex];
        if (sinceVersion >= page.version) {
            return {};
        }
        if (sinceVersion < page.created) {
            return {.y = 0, .height = page.height};  // the caller has never seen this page
        }
        uint32_t begin = page.height;
        uint32_t end = 0;
        for (const Page_t::Change_t& change : page.changes) {
            if (change.version > sinceVersion) {
                begin = std::min(begin, change.begin);
                end = std::max(end, change.end);
            }
        }
        return end > begin ? TextAtlasRows_t{.y = begin, .height = end - begin} : TextAtlasRows_t{};
    }

    void clearAtlas() override {
        m_pages.clear();
        m_slots.clear();
        ++m_atlasGeneration;
    }

    TextStats_t stats() const override {
        TextStats_t stats;
        stats.fonts = static_cast<uint32_t>(m_fonts.size());
        stats.families = static_cast<uint32_t>(m_families.size());
        stats.glyphsCached = static_cast<uint32_t>(m_slots.size());
        stats.glyphsRasterized = m_glyphsRasterized;
        stats.pages = static_cast<uint32_t>(m_pages.size());
        stats.atlasGeneration = m_atlasGeneration;
        stats.shapeCacheEntries = static_cast<uint32_t>(m_shapeCache.size());
        stats.shapeCacheHits = m_shapeHits;
        stats.shapeCacheMisses = m_shapeMisses;
        return stats;
    }

private:
    FontId_t fail(std::string message) {
        ZIGZAG_LOG_WARN("text", "{}", message);
        m_lastError = std::move(message);
        return kNoFont;
    }

    void defineInt(const char* name, const char* description, int value, float minimum, float maximum) {
        if (!m_vars->defined(name)) {
            m_vars->define({.name = name, .description = description, .defaultValue = value, .minimum = minimum, .maximum = maximum});
        }
    }

    int intVar(const char* name, int fallback) const {
        return m_vars != nullptr && m_vars->defined(name) ? m_vars->getInt(name) : fallback;
    }

    const Font_t* fontOf(FontId_t font) const {
        return font == kNoFont || font > m_fonts.size() ? nullptr : m_fonts[font - 1].get();
    }

    const std::vector<FontId_t>* familyOf(FamilyId_t family) const {
        return family == kNoFamily || family > m_families.size() ? nullptr : &m_families[family - 1];
    }

    std::vector<text::ShapeFont_t> shapeFonts(const std::vector<FontId_t>& family) const {
        std::vector<text::ShapeFont_t> fonts;
        for (const FontId_t id : family) {
            const Font_t* font = fontOf(id);
            fonts.push_back({id, font->hb, static_cast<float>(font->metrics.unitsPerEm)});
        }
        return fonts;
    }

    // Shaped once per (family, text, direction, language, features); positions are in em, so any size reuses it.
    std::shared_ptr<const text::Paragraph_t> paragraph(FamilyId_t family, std::string_view utf8, const ShapeOptions_t& options) {
        std::string key = std::to_string(family);
        key += '\x1f';
        key += static_cast<char>('0' + static_cast<int>(options.direction));
        key += '\x1f';
        key += options.language;
        for (const std::string& feature : options.features) {
            key += '\x1e';
            key += feature;
        }
        key += '\x1f';
        key += utf8;
        if (const auto it = m_shapeCache.find(key); it != m_shapeCache.end()) {
            ++m_shapeHits;
            return it->second;
        }
        ++m_shapeMisses;
        auto shaped = std::make_shared<const text::Paragraph_t>(text::shapeParagraph(utf8, shapeFonts(*familyOf(family)), options));
        const auto limit = static_cast<std::size_t>(std::max(0, intVar("text_shape_cache", kDefaultShapeCache)));
        if (m_shapeCache.size() >= limit) {
            m_shapeCache.clear();
        }
        if (limit > 0) {
            m_shapeCache.emplace(std::move(key), shaped);
        }
        return shaped;
    }

    text::LineMetrics_t lineMetricsOf(FamilyId_t family, const LayoutOptions_t& options) const {
        const FontMetrics_t& metrics = fontOf(familyOf(family)->front())->metrics;
        const float size = options.shape.size;
        text::LineMetrics_t result;
        result.ascent = fontUnitsToPixels(metrics, static_cast<float>(metrics.ascent), size);
        result.descent = fontUnitsToPixels(metrics, static_cast<float>(metrics.descent), size);
        result.lineHeight = options.lineHeight > 0.0f ? options.lineHeight
                                                       : fontUnitsToPixels(metrics, static_cast<float>(metrics.lineHeight), size);
        return result;
    }

    // splitLines false: the whole text is one paragraph ('\n' shaped like any character).
    std::optional<text::LaidOut_t> build(FamilyId_t family, std::string_view utf8, const LayoutOptions_t& options, bool splitLines) {
        if (familyOf(family) == nullptr || !(options.shape.size > 0.0f) || utf8.size() >= std::numeric_limits<uint32_t>::max()) {
            m_lastError = "text: unknown family, a size <= 0 or text too long";
            return std::nullopt;
        }
        std::vector<std::shared_ptr<const text::Paragraph_t>> shaped;
        std::vector<text::ParagraphRef_t> refs;
        std::size_t start = 0;
        while (true) {
            const std::size_t newline = splitLines ? utf8.find('\n', start) : std::string_view::npos;
            std::size_t end = newline == std::string_view::npos ? utf8.size() : newline;
            if (newline != std::string_view::npos && end > start && utf8[end - 1] == '\r') {
                --end;
            }
            shaped.push_back(paragraph(family, utf8.substr(start, end - start), options.shape));
            refs.push_back({shaped.back().get(), static_cast<uint32_t>(start)});
            if (newline == std::string_view::npos) {
                break;
            }
            start = newline + 1;
        }
        std::shared_ptr<const text::Paragraph_t> ellipsis = std::make_shared<const text::Paragraph_t>();
        if (options.ellipsis) {
            const bool hasEllipsis = std::ranges::any_of(*familyOf(family), [this](FontId_t id) { return hasGlyph(id, U'…'); });
            ellipsis = paragraph(family, hasEllipsis ? "…" : "...", options.shape);
        }
        return text::layoutParagraphs(refs, *ellipsis, options, lineMetricsOf(family, options), static_cast<uint32_t>(utf8.size()));
    }

    GlyphKey_t keyOf(FontId_t font, uint32_t glyph, float size) const {
        const bool sdf = fontOf(font)->desc.raster == EGlyphRaster::kSdf;
        const auto sizeKey = sdf ? 0u : static_cast<uint32_t>(std::max(1L, std::lround(size * 64.0f)));
        return {font, glyph, sizeKey};
    }

    // Rasterizes and packs every glyph of the layout that the atlas does not have yet, in first-use order.
    void ensureGlyphs(const std::vector<text::PlacedGlyph_t>& glyphs, float size) {
        std::vector<RasterJob_t> jobs;
        std::unordered_set<uint64_t> queued;
        const auto sdfSize = static_cast<float>(intVar("text_sdf_size", kDefaultSdfSize));
        for (const text::PlacedGlyph_t& glyph : glyphs) {
            const GlyphKey_t key = keyOf(glyph.font, glyph.glyph, size);
            const uint64_t packed = packKey(key);
            if (m_slots.contains(packed) || !queued.insert(packed).second) {
                continue;
            }
            const bool sdf = key.sizeKey == 0;
            jobs.push_back({key, sdf ? sdfSize : static_cast<float>(key.sizeKey) / 64.0f, sdf, {}});
        }
        if (jobs.empty()) {
            return;
        }
        rasterizeAll(jobs);
        for (RasterJob_t& job : jobs) {
            m_slots[packKey(job.key)] = pack(job);
        }
        m_glyphsRasterized += static_cast<uint32_t>(jobs.size());
    }

    // Many glyphs: in jobs on the thread pool, each with its own FreeType library and faces (FreeType objects
    // are not shared between threads). The results do not depend on which thread made them.
    void rasterizeAll(std::vector<RasterJob_t>& jobs) {
        const int spread = intVar("text_sdf_spread", kDefaultSdfSpread);
        if (jobs.size() < kParallelGlyphs || threading::get() == nullptr) {
            setSpread(m_library, spread);
            for (RasterJob_t& job : jobs) {
                job.result = rasterize(fontOf(job.key.font)->face, job.key.glyph, job.size, job.sdf);
            }
            return;
        }
        const auto chunks = static_cast<uint32_t>((jobs.size() + kGlyphsPerJob - 1) / kGlyphsPerJob);
        threading::forEach(chunks, [&](uint32_t chunk) {
            FT_Library library = nullptr;
            if (FT_Init_FreeType(&library) != 0) {
                return;
            }
            setSpread(library, spread);
            std::unordered_map<FontId_t, FT_Face> faces;
            const std::size_t end = std::min(jobs.size(), (chunk + 1) * kGlyphsPerJob);
            for (std::size_t i = chunk * kGlyphsPerJob; i < end; ++i) {
                RasterJob_t& job = jobs[i];
                FT_Face& face = faces[job.key.font];
                const Font_t* font = fontOf(job.key.font);
                if (face == nullptr && FT_New_Memory_Face(library, font->bytes.data(), static_cast<FT_Long>(font->bytes.size()),
                                                          static_cast<FT_Long>(font->desc.faceIndex), &face) != 0) {
                    face = nullptr;
                    continue;
                }
                job.result = rasterize(face, job.key.glyph, job.size, job.sdf);
            }
            FT_Done_FreeType(library);  // frees the faces too
        });
    }

    // Finds room on a page of the right kind (a new page when none has room) and copies the pixels in.
    Slot_t pack(const RasterJob_t& job) {
        Slot_t slot;
        const GlyphBitmap_t& bitmap = job.result;
        if (bitmap.width == 0 || bitmap.height == 0) {
            return slot;
        }
        const EGlyphRaster raster = job.sdf ? EGlyphRaster::kSdf : EGlyphRaster::kBitmap;
        const float spread = job.sdf ? static_cast<float>(intVar("text_sdf_spread", kDefaultSdfSpread)) : 0.0f;
        std::optional<std::pair<uint32_t, uint32_t>> place;
        std::size_t pageIndex = 0;
        for (; pageIndex < m_pages.size() && !place; ++pageIndex) {
            Page_t& page = m_pages[pageIndex];
            if (page.raster == raster && page.spread == spread) {
                place = allocate(page, bitmap.width, bitmap.height);
            }
        }
        if (place) {
            --pageIndex;
        } else {
            const auto side = static_cast<uint32_t>(intVar("text_atlas_page_size", kDefaultPageSize));
            Page_t page;
            page.width = side;
            page.height = side;
            page.raster = raster;
            page.spread = spread;
            page.pixels.assign(static_cast<std::size_t>(side) * side, std::byte{0});
            page.created = m_atlasVersion + 1;
            place = allocate(page, bitmap.width, bitmap.height);
            if (!place) {
                ZIGZAG_LOG_WARN("text", "glyph {}x{} is larger than an atlas page ({}): not drawn", bitmap.width, bitmap.height, side);
                return slot;
            }
            m_pages.push_back(std::move(page));
            pageIndex = m_pages.size() - 1;
        }
        Page_t& page = m_pages[pageIndex];
        const auto [x, y] = *place;
        for (uint32_t row = 0; row < bitmap.height; ++row) {
            std::copy_n(bitmap.pixels.begin() + static_cast<std::ptrdiff_t>(row * bitmap.width), bitmap.width,
                        page.pixels.begin() + static_cast<std::ptrdiff_t>((y + row) * page.width + x));
        }
        page.version = ++m_atlasVersion;
        recordChange(page, y, y + bitmap.height);
        slot = {false, static_cast<uint32_t>(pageIndex), x, y, bitmap.width, bitmap.height, bitmap.left, bitmap.top, job.size};
        return slot;
    }

    void makeQuads(text::LaidOut_t& laidOut, float size) {
        TextLayout_t& layout = laidOut.layout;
        std::size_t next = 0;
        for (uint32_t index = 0; index < layout.lines.size(); ++index) {
            TextLine_t& line = layout.lines[index];
            line.firstQuad = static_cast<uint32_t>(layout.quads.size());
            for (; next < laidOut.glyphs.size() && laidOut.glyphs[next].line == index; ++next) {
                const text::PlacedGlyph_t& glyph = laidOut.glyphs[next];
                const auto it = m_slots.find(packKey(keyOf(glyph.font, glyph.glyph, size)));
                if (it == m_slots.end() || it->second.empty) {
                    continue;
                }
                layout.quads.push_back(quadOf(glyph, it->second, line.baseline, size));
            }
            line.quadCount = static_cast<uint32_t>(layout.quads.size()) - line.firstQuad;
        }
    }

    GlyphQuad_t quadOf(const text::PlacedGlyph_t& glyph, const Slot_t& slot, float baseline, float size) const {
        const Page_t& page = m_pages[slot.page];
        GlyphQuad_t quad;
        if (page.raster == EGlyphRaster::kBitmap) {
            quad.rect = {std::round(glyph.x + slot.left), std::round(baseline + glyph.offsetY - slot.top),
                         static_cast<float>(slot.width), static_cast<float>(slot.height)};
        } else {
            const float scale = size / slot.rasterSize;
            quad.rect = {glyph.x + slot.left * scale, baseline + glyph.offsetY - slot.top * scale,
                         static_cast<float>(slot.width) * scale, static_cast<float>(slot.height) * scale};
        }
        const auto pageWidth = static_cast<float>(page.width);
        const auto pageHeight = static_cast<float>(page.height);
        quad.uv = {static_cast<float>(slot.x) / pageWidth, static_cast<float>(slot.y) / pageHeight,
                   static_cast<float>(slot.width) / pageWidth, static_cast<float>(slot.height) / pageHeight};
        quad.page = slot.page;
        quad.byteIndex = glyph.byteStart;
        quad.font = glyph.font;
        quad.glyph = glyph.glyph;
        return quad;
    }

    FT_Library m_library = nullptr;
    IVars* m_vars = nullptr;
    std::vector<std::unique_ptr<Font_t>> m_fonts;
    std::vector<std::vector<FontId_t>> m_families;
    std::string m_lastError;

    std::unordered_map<std::string, std::shared_ptr<const text::Paragraph_t>> m_shapeCache;
    uint64_t m_shapeHits = 0;
    uint64_t m_shapeMisses = 0;

    std::vector<Page_t> m_pages;
    std::unordered_map<uint64_t, Slot_t> m_slots;
    uint32_t m_glyphsRasterized = 0;
    uint32_t m_atlasGeneration = 0;
    uint32_t m_atlasVersion = 0;  // never restarts, so a page made after clearAtlas() is newer than anything seen
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CText, IText, kTextInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
