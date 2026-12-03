#include "engine/interface/i_text.hpp"
#include "engine/interface/i_vars.hpp"
#include "tests/e2e/modules.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

// Numbers below come from DejaVu Sans (2048 units per em) at size 20.48 px, where one font unit is 0.01 px:
// a 1255, b 1300, c 1126, d 1300, space 651, ellipsis 2048, ascent 1901, descent -483, line height 2384.

namespace {

using namespace zigzag;

constexpr float kSize = 20.48f;
constexpr float kNear = 1e-3f;

struct Fonts_t {
    FontId_t full = kNoFont;      // fonts/DejaVuSans.ttf
    FontId_t ascii = kNoFont;     // fonts/DejaVuSansAscii.ttf: the same font cut down to U+0020..U+007E
    FontId_t sdf = kNoFont;       // DejaVu Sans rasterized as SDF
    FamilyId_t sans = kNoFamily;  // {full}
    FamilyId_t fallback = kNoFamily;  // {ascii, full}
    FamilyId_t asciiOnly = kNoFamily;
    FamilyId_t sdfSans = kNoFamily;
};

class Text : public testing::Test {
protected:
    void SetUp() override {
        text = e2e::interfaceOf<IText>("text", kTextInterface);
        ASSERT_NE(text, nullptr);
        static Fonts_t loaded;  // the module instance is shared by every test: load once
        if (loaded.full == kNoFont) {
            loaded.full = text->loadFontFile("fonts/DejaVuSans.ttf");
            loaded.ascii = text->loadFontFile("fonts/DejaVuSansAscii.ttf");
            loaded.sdf = text->loadFontFile("fonts/DejaVuSans.ttf", {.raster = EGlyphRaster::kSdf});
            const std::vector<FontId_t> sans{loaded.full};
            const std::vector<FontId_t> fallback{loaded.ascii, loaded.full};
            const std::vector<FontId_t> asciiOnly{loaded.ascii};
            const std::vector<FontId_t> sdfSans{loaded.sdf};
            loaded.sans = text->createFamily(sans);
            loaded.fallback = text->createFamily(fallback);
            loaded.asciiOnly = text->createFamily(asciiOnly);
            loaded.sdfSans = text->createFamily(sdfSans);
        }
        fonts = loaded;
        ASSERT_NE(fonts.full, kNoFont) << text->lastError();
        ASSERT_NE(fonts.ascii, kNoFont) << text->lastError();
        ASSERT_NE(fonts.sdf, kNoFont) << text->lastError();
        ASSERT_NE(fonts.sans, kNoFamily);
    }

    static ShapeOptions_t shapeOptions(std::vector<std::string> features = {}) {
        ShapeOptions_t options;
        options.size = kSize;
        options.features = std::move(features);
        return options;
    }

    static LayoutOptions_t layoutOptions(float maxWidth, ETextWrap wrap = ETextWrap::kWord, ETextAlignment align = ETextAlignment::kLeft) {
        LayoutOptions_t options;
        options.shape = shapeOptions();
        options.maxWidth = maxWidth;
        options.wrap = wrap;
        options.align = align;
        return options;
    }

    static std::vector<ShapedGlyph_t> glyphsOf(const ShapeResult_t& result) {
        std::vector<ShapedGlyph_t> glyphs;
        for (const GlyphRun_t& run : result.runs) {
            glyphs.insert(glyphs.end(), run.glyphs.begin(), run.glyphs.end());
        }
        return glyphs;
    }

    static const TextCluster_t* clusterAt(const TextLayout_t& layout, uint32_t byteStart) {
        const auto it = std::ranges::find(layout.clusters, byteStart, &TextCluster_t::byteStart);
        return it == layout.clusters.end() ? nullptr : &*it;
    }

    IText* text = nullptr;
    Fonts_t fonts;
};

TEST_F(Text, FontMetricsOfTheFixture) {
    const std::optional<FontMetrics_t> metrics = text->metrics(fonts.full);
    ASSERT_TRUE(metrics.has_value());
    EXPECT_EQ(metrics->unitsPerEm, 2048u);
    EXPECT_EQ(metrics->ascent, 1901);
    EXPECT_EQ(metrics->descent, -483);
    EXPECT_EQ(metrics->lineGap, 0);
    EXPECT_EQ(metrics->lineHeight, 2384);
    EXPECT_EQ(metrics->glyphCount, 6253u);
    EXPECT_EQ(metrics->familyName, "DejaVu Sans");
    EXPECT_NEAR(fontUnitsToPixels(*metrics, 1901.0f, kSize), 19.01f, kNear);

    EXPECT_TRUE(text->hasGlyph(fonts.full, U'ş'));
    EXPECT_FALSE(text->hasGlyph(fonts.ascii, U'ş'));
    EXPECT_FALSE(text->metrics(kNoFont).has_value());

    EXPECT_EQ(text->loadFontFile("fonts/no_such_font.ttf"), kNoFont);
    EXPECT_FALSE(text->lastError().empty());
    const std::vector<uint8_t> garbage(64, 7);
    EXPECT_EQ(text->loadFont(garbage), kNoFont);
    const std::vector<FontId_t> unknown{9999};
    EXPECT_EQ(text->createFamily(unknown), kNoFamily);
}

TEST_F(Text, KerningAndLigaturesChangeAdvances) {
    // A V: kerned 1270 + 1401, unkerned 1401 + 1401.
    EXPECT_NEAR(text->shape(fonts.sans, "AV", shapeOptions()).advance, 26.71f, kNear);
    EXPECT_NEAR(text->shape(fonts.sans, "AV", shapeOptions({"-kern"})).advance, 28.02f, kNear);

    // "office": o + ffi ligature (1980) + c + e, or o f f i c e.
    const ShapeResult_t ligature = text->shape(fonts.sans, "office", shapeOptions());
    const ShapeResult_t plain = text->shape(fonts.sans, "office", shapeOptions({"-liga"}));
    EXPECT_EQ(glyphsOf(ligature).size(), 4u);
    EXPECT_EQ(glyphsOf(plain).size(), 6u);
    EXPECT_NEAR(ligature.advance, 56.19f, kNear);
    EXPECT_NEAR(plain.advance, 56.50f, kNear);
    EXPECT_EQ(glyphsOf(ligature)[1].byteIndex, 1u) << "the ligature belongs to the cluster of its first letter";
}

TEST_F(Text, TurkishLettersAndCombiningMarks) {
    // İ ı i I: four different glyphs, none missing, two bytes for each of the first two.
    const std::vector<ShapedGlyph_t> turkish = glyphsOf(text->shape(fonts.sans, "İıiI", shapeOptions()));
    ASSERT_EQ(turkish.size(), 4u);
    const std::vector<uint32_t> expectedGlyphs{242, 243, 76, 44};
    const std::vector<uint32_t> expectedBytes{0, 2, 4, 5};
    const std::vector<float> expectedAdvances{6.04f, 5.69f, 5.69f, 6.04f};
    for (std::size_t i = 0; i < turkish.size(); ++i) {
        EXPECT_EQ(turkish[i].glyph, expectedGlyphs[i]) << i;
        EXPECT_EQ(turkish[i].byteIndex, expectedBytes[i]) << i;
        EXPECT_NEAR(turkish[i].advance, expectedAdvances[i], kNear) << i;
    }
    ShapeOptions_t turkishLanguage = shapeOptions();
    turkishLanguage.language = "tr";
    EXPECT_EQ(glyphsOf(text->shape(fonts.sans, "İı", turkishLanguage)).size(), 2u);

    // e + U+0301 becomes the precomposed é.
    const std::vector<ShapedGlyph_t> composed = glyphsOf(text->shape(fonts.sans, "é", shapeOptions()));
    ASSERT_EQ(composed.size(), 1u);
    EXPECT_NE(composed[0].glyph, 0u);
    EXPECT_NEAR(composed[0].advance, 12.60f, kNear);

    // x + U+0301 has no precomposed form: the mark is positioned on the x and shares its cluster.
    const std::vector<ShapedGlyph_t> marked = glyphsOf(text->shape(fonts.sans, "x́y", shapeOptions()));
    ASSERT_EQ(marked.size(), 3u);
    EXPECT_EQ(marked[1].glyph, 690u);
    EXPECT_EQ(marked[1].byteIndex, 0u);
    EXPECT_NEAR(marked[1].advance, 0.0f, kNear);
    EXPECT_NEAR(marked[1].x, 12.12f - 0.90f, kNear);
    EXPECT_EQ(marked[2].byteIndex, 3u);

    const TextLayout_t layout = text->layout(fonts.sans, "x́y", layoutOptions(0.0f));
    EXPECT_EQ(text->nextCaretStop(layout, 0), 3u) << "the caret never stops between a letter and its mark";
    EXPECT_EQ(text->nextCaretStop(layout, 3), 4u);
    EXPECT_EQ(text->nextCaretStop(layout, 4), 4u);
    EXPECT_EQ(text->previousCaretStop(layout, 4), 3u);
    EXPECT_EQ(text->previousCaretStop(layout, 3), 0u);
}

TEST_F(Text, FallbackTakesTheNextFontForAMissingGlyph) {
    const ShapeResult_t result = text->shape(fonts.fallback, "aşb", shapeOptions());
    const std::vector<ShapedGlyph_t> glyphs = glyphsOf(result);
    ASSERT_EQ(glyphs.size(), 3u);
    EXPECT_EQ(glyphs[0].font, fonts.ascii);
    EXPECT_EQ(glyphs[1].font, fonts.full);
    EXPECT_NE(glyphs[1].glyph, 0u);
    EXPECT_EQ(glyphs[2].font, fonts.ascii);
    EXPECT_EQ(result.runs.size(), 3u);

    const std::vector<ShapedGlyph_t> missing = glyphsOf(text->shape(fonts.asciiOnly, "aşb", shapeOptions()));
    ASSERT_EQ(missing.size(), 3u);
    EXPECT_EQ(missing[1].glyph, 0u) << "no font of the family has it: .notdef of the first font";
    EXPECT_EQ(missing[1].font, fonts.ascii);
}

TEST_F(Text, WordWrapBreaksAtSpacesAgainstKnownNumbers) {
    const TextLayout_t layout = text->layout(fonts.sans, "aaa bbb ccc", layoutOptions(80.0f));
    ASSERT_EQ(layout.lines.size(), 2u);
    EXPECT_EQ(layout.lines[0].byteStart, 0u);
    EXPECT_EQ(layout.lines[0].byteEnd, 4u) << "the space stays on the first line";
    EXPECT_EQ(layout.lines[1].byteStart, 4u);
    EXPECT_EQ(layout.lines[1].byteEnd, 11u);
    EXPECT_NEAR(layout.lines[0].width, 37.65f, kNear) << "the trailing space hangs";
    EXPECT_NEAR(layout.lines[1].width, 79.29f, kNear);
    EXPECT_NEAR(layout.lines[0].y, 0.0f, kNear);
    EXPECT_NEAR(layout.lines[1].y, 23.84f, kNear);
    EXPECT_NEAR(layout.lines[0].baseline, 19.01f, kNear);
    EXPECT_NEAR(layout.lines[1].baseline, 42.85f, kNear);
    EXPECT_NEAR(layout.width, 79.29f, kNear);
    EXPECT_NEAR(layout.height, 47.68f, kNear);
    EXPECT_FALSE(layout.truncated);
    EXPECT_EQ(layout.quads.size(), 9u) << "spaces have no quad";
    EXPECT_EQ(layout.lines[0].quadCount, 3u);
    EXPECT_EQ(layout.lines[1].firstQuad, 3u);

    const TextSize_t size = text->measure(fonts.sans, "aaa bbb ccc", layoutOptions(80.0f));
    EXPECT_NEAR(size.width, 79.29f, kNear);
    EXPECT_NEAR(size.height, 47.68f, kNear);
    EXPECT_EQ(size.lines, 2u);

    // A word longer than the width breaks anywhere; character wrapping breaks between any two letters.
    EXPECT_EQ(text->measure(fonts.sans, "aaaaaa", layoutOptions(30.0f)).lines, 3u);
    EXPECT_EQ(text->measure(fonts.sans, "aaaaaa", layoutOptions(30.0f, ETextWrap::kCharacter)).lines, 3u);
    EXPECT_EQ(text->measure(fonts.sans, "aaa bbb ccc", layoutOptions(80.0f, ETextWrap::kNone)).lines, 1u);
    // '\n' always breaks; an empty paragraph is an empty line.
    EXPECT_EQ(text->measure(fonts.sans, "a\n\nb", layoutOptions(0.0f)).lines, 3u);
    EXPECT_EQ(text->measure(fonts.sans, "", layoutOptions(0.0f)).lines, 1u);
}

TEST_F(Text, AlignmentMovesLines) {
    const TextLayout_t right = text->layout(fonts.sans, "aaa bbb ccc", layoutOptions(80.0f, ETextWrap::kWord, ETextAlignment::kRight));
    ASSERT_EQ(right.lines.size(), 2u);
    EXPECT_NEAR(right.lines[0].x, 42.35f, kNear);
    EXPECT_NEAR(right.lines[1].x, 0.71f, kNear);
    ASSERT_NE(clusterAt(right, 0), nullptr);
    EXPECT_NEAR(clusterAt(right, 0)->x0, 42.35f, kNear);

    const TextLayout_t center = text->layout(fonts.sans, "aaa bbb ccc", layoutOptions(80.0f, ETextWrap::kWord, ETextAlignment::kCenter));
    EXPECT_NEAR(center.lines[0].x, 21.175f, kNear);

    // Justify: the first line's one inner space takes the 16.84 px left over; the last line stays left.
    const TextLayout_t justified =
        text->layout(fonts.sans, "aaa bbb ccc ddd", layoutOptions(100.0f, ETextWrap::kWord, ETextAlignment::kJustify));
    ASSERT_EQ(justified.lines.size(), 2u);
    EXPECT_NEAR(justified.lines[0].width, 100.0f, kNear);
    ASSERT_NE(clusterAt(justified, 4), nullptr);
    EXPECT_NEAR(clusterAt(justified, 4)->x0, 61.0f, kNear);
    EXPECT_NEAR(justified.lines[1].x, 0.0f, kNear);
    EXPECT_NEAR(justified.lines[1].width, 79.29f, kNear);
}

TEST_F(Text, EllipsisAndMaxLinesCutText) {
    LayoutOptions_t options = layoutOptions(60.0f, ETextWrap::kNone);
    options.ellipsis = true;
    const TextLayout_t cut = text->layout(fonts.sans, "aaa bbb ccc", options);
    ASSERT_EQ(cut.lines.size(), 1u);
    EXPECT_TRUE(cut.truncated);
    EXPECT_TRUE(cut.lines[0].ellipsis);
    EXPECT_EQ(cut.lines[0].byteEnd, 3u);
    EXPECT_NEAR(cut.lines[0].width, 37.65f + 20.48f, kNear);
    ASSERT_EQ(cut.quads.size(), 4u) << "a a a …";
    EXPECT_EQ(cut.quads.back().byteIndex, 3u) << "the ellipsis points at where the text was cut";
    EXPECT_EQ(cut.clusters.size(), 3u);

    LayoutOptions_t twoLines = layoutOptions(45.0f);
    twoLines.maxLines = 2;
    const TextLayout_t plain = text->layout(fonts.sans, "aaa bbb ccc", twoLines);
    ASSERT_EQ(plain.lines.size(), 2u);
    EXPECT_TRUE(plain.truncated);
    EXPECT_EQ(plain.lines[1].byteEnd, 8u);

    twoLines.ellipsis = true;
    const TextLayout_t ellipsis = text->layout(fonts.sans, "aaa bbb ccc", twoLines);
    ASSERT_EQ(ellipsis.lines.size(), 2u);
    EXPECT_TRUE(ellipsis.lines[1].ellipsis);
    EXPECT_EQ(ellipsis.lines[1].byteEnd, 5u) << "b + … is the most that fits 45 px";
    EXPECT_NEAR(ellipsis.lines[1].width, 13.0f + 20.48f, kNear);

    const TextLayout_t fits = text->layout(fonts.sans, "aaa", options);
    EXPECT_FALSE(fits.truncated);
    EXPECT_FALSE(fits.lines[0].ellipsis);
}

TEST_F(Text, CaretAndHitTestRoundTrip) {
    for (const char* sample : {"Hello world", "aaa bbb ccc", "a\n\nb", "x́y"}) {
        const TextLayout_t layout = text->layout(fonts.sans, sample, layoutOptions(80.0f));
        uint32_t index = 0;
        while (true) {
            const TextCaret_t caret = text->caret(layout, index);
            EXPECT_EQ(text->hitTest(layout, {caret.x, caret.y + caret.height * 0.5f}), index) << sample << " at " << index;
            const uint32_t next = text->nextCaretStop(layout, index);
            if (next == index) {
                break;
            }
            EXPECT_EQ(text->previousCaretStop(layout, next), index) << sample;
            index = next;
        }
        EXPECT_EQ(index, layout.textLength) << sample;
    }

    const TextLayout_t layout = text->layout(fonts.sans, "aaa bbb ccc", layoutOptions(80.0f));
    const TextCaret_t secondLine = text->caret(layout, 4);
    EXPECT_EQ(secondLine.line, 1u) << "at a soft break the caret starts the next line";
    EXPECT_NEAR(secondLine.x, 0.0f, kNear);
    EXPECT_NEAR(secondLine.y, 23.84f, kNear);
    EXPECT_NEAR(secondLine.height, 23.84f, kNear);
    EXPECT_NEAR(text->caret(layout, 2).x, 25.10f, kNear);
    EXPECT_EQ(text->hitTest(layout, {-50.0f, -50.0f}), 0u);
    EXPECT_EQ(text->hitTest(layout, {500.0f, 500.0f}), 11u);

    const std::vector<TextRect_t> one = text->selectionRects(layout, 1, 3);
    ASSERT_EQ(one.size(), 1u);
    EXPECT_NEAR(one[0].x, 12.55f, kNear);
    EXPECT_NEAR(one[0].width, 25.10f, kNear);
    const std::vector<TextRect_t> two = text->selectionRects(layout, 0, 11);
    ASSERT_EQ(two.size(), 2u);
    EXPECT_NEAR(two[1].y, 23.84f, kNear);
    EXPECT_TRUE(text->selectionRects(layout, 3, 3).empty());
}

TEST_F(Text, RightToLeftRunsAreInVisualOrder) {
    // ש ל ו ם (two bytes each) is drawn right to left: the last letter comes first on screen.
    const ShapeResult_t hebrew = text->shape(fonts.sans, "שלום", shapeOptions());
    ASSERT_EQ(hebrew.runs.size(), 1u);
    EXPECT_TRUE(hebrew.runs[0].rtl);
    EXPECT_EQ(hebrew.runs[0].level, 1u);
    const std::vector<ShapedGlyph_t> glyphs = glyphsOf(hebrew);
    ASSERT_EQ(glyphs.size(), 4u);
    const std::vector<uint32_t> expectedBytes{6, 4, 2, 0};
    for (std::size_t i = 0; i < glyphs.size(); ++i) {
        EXPECT_EQ(glyphs[i].byteIndex, expectedBytes[i]) << i;
    }
    EXPECT_NEAR(glyphs[0].advance, 13.59f, kNear);
    EXPECT_NEAR(hebrew.advance, 13.59f + 5.58f + 11.64f + 14.51f, kNear);

    // Arabic joins: سلام is three glyphs (lam-alef is one), all present.
    const std::vector<ShapedGlyph_t> arabic = glyphsOf(text->shape(fonts.sans, "سلام", shapeOptions()));
    EXPECT_EQ(arabic.size(), 3u);
    for (const ShapedGlyph_t& glyph : arabic) {
        EXPECT_NE(glyph.glyph, 0u);
    }

    // Mixed: "abc " left to right, then the Hebrew word reversed after it.
    const ShapeResult_t mixed = text->shape(fonts.sans, "abc שלום", shapeOptions());
    ASSERT_GE(mixed.runs.size(), 2u);
    EXPECT_FALSE(mixed.runs.front().rtl);
    EXPECT_TRUE(mixed.runs.back().rtl);
    EXPECT_EQ(mixed.runs.back().glyphs.front().byteIndex, 10u);

    // Caret in right-to-left text: before the first letter is the right edge, the end is the left edge.
    const TextLayout_t layout = text->layout(fonts.sans, "שלום", layoutOptions(0.0f));
    ASSERT_EQ(layout.lines.size(), 1u);
    EXPECT_TRUE(layout.lines[0].rtl);
    EXPECT_NEAR(text->caret(layout, 0).x, hebrew.advance, kNear);
    EXPECT_NEAR(text->caret(layout, 8).x, 0.0f, kNear);
    EXPECT_EQ(text->hitTest(layout, {hebrew.advance - 1.0f, 5.0f}), 0u);
    EXPECT_EQ(text->hitTest(layout, {1.0f, 5.0f}), 8u);

    // Forced right-to-left base: Latin keeps its order inside.
    ShapeOptions_t rtl = shapeOptions();
    rtl.direction = ETextDirection::kRtl;
    const std::vector<ShapedGlyph_t> latin = glyphsOf(text->shape(fonts.sans, "abc", rtl));
    ASSERT_EQ(latin.size(), 3u);
    EXPECT_EQ(latin[0].byteIndex, 0u);
    EXPECT_EQ(latin[2].byteIndex, 2u);
}

TEST_F(Text, SameTextShapedTwiceHitsTheCache) {
    const TextStats_t before = text->stats();
    (void)text->shape(fonts.sans, "cache test 1", shapeOptions());
    const TextStats_t first = text->stats();
    EXPECT_EQ(first.shapeCacheMisses, before.shapeCacheMisses + 1);
    (void)text->shape(fonts.sans, "cache test 1", shapeOptions());
    const TextStats_t second = text->stats();
    EXPECT_EQ(second.shapeCacheHits, first.shapeCacheHits + 1);
    EXPECT_EQ(second.shapeCacheMisses, first.shapeCacheMisses);

    LayoutOptions_t bigger = layoutOptions(0.0f);
    bigger.shape.size = 40.0f;
    (void)text->measure(fonts.sans, "cache test 1", bigger);
    EXPECT_EQ(text->stats().shapeCacheHits, second.shapeCacheHits + 1) << "the size is not part of the key";
    (void)text->shape(fonts.sans, "cache test 1", shapeOptions({"-kern"}));
    EXPECT_EQ(text->stats().shapeCacheMisses, second.shapeCacheMisses + 1) << "features are";
}

TEST_F(Text, AtlasGrowsAndReportsDirtyRows) {
    auto* factory = e2e::interfaceOf<IVarsFactory>("vars", kVarsFactoryInterface);
    ASSERT_NE(factory, nullptr);
    IVars* vars = factory->createVars();
    text->bindVars(vars);
    ASSERT_TRUE(vars->set("text_atlas_page_size", 128).has_value());
    vars->commit();
    text->clearAtlas();
    const uint32_t generation = text->stats().atlasGeneration;

    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    LayoutOptions_t options = layoutOptions(0.0f);
    options.shape.size = 40.0f;
    const TextLayout_t layout = text->layout(fonts.sans, alphabet, options);
    EXPECT_EQ(layout.quads.size(), alphabet.size());

    const std::vector<TextAtlasPage_t> pages = text->atlasPages();
    ASSERT_GT(pages.size(), 1u) << "62 glyphs at 40 px do not fit one 128 x 128 page";
    EXPECT_EQ(text->stats().pages, pages.size());
    EXPECT_EQ(text->stats().glyphsCached, alphabet.size());
    for (const TextAtlasPage_t& page : pages) {
        EXPECT_EQ(page.width, 128u);
        EXPECT_EQ(page.height, 128u);
        EXPECT_EQ(page.raster, EGlyphRaster::kBitmap);
        EXPECT_EQ(page.pixels.size(), 128u * 128u);
        EXPECT_GT(page.version, 0u);
    }
    // A drawer that has never seen a page gets all of it; one that is up to date gets nothing.
    for (uint32_t i = 0; i < pages.size(); ++i) {
        const TextAtlasRows_t all = text->changedRows(i, 0);
        EXPECT_EQ(all.y, 0u);
        EXPECT_EQ(all.height, pages[i].height);
        EXPECT_TRUE(std::ranges::any_of(rowPixels(pages[i], all), [](std::byte b) { return b != std::byte{0}; }));
        EXPECT_EQ(text->changedRows(i, pages[i].version).height, 0u);
    }
    EXPECT_EQ(text->changedRows(static_cast<uint32_t>(pages.size()), 0).height, 0u) << "no such page";
    for (const GlyphQuad_t& quad : layout.quads) {
        EXPECT_LT(quad.page, pages.size());
        EXPECT_GE(quad.uv.x, 0.0f);
        EXPECT_LE(quad.uv.x + quad.uv.width, 1.0f);
        EXPECT_LE(quad.uv.y + quad.uv.height, 1.0f);
        EXPECT_GT(quad.rect.width, 0.0f);
    }

    const uint32_t rasterized = text->stats().glyphsRasterized;
    (void)text->layout(fonts.sans, alphabet, options);
    EXPECT_EQ(text->stats().glyphsRasterized, rasterized) << "known glyphs come from the atlas";
    for (uint32_t i = 0; i < pages.size(); ++i) {
        EXPECT_EQ(text->changedRows(i, pages[i].version).height, 0u);
    }
    (void)text->layout(fonts.sans, "@", options);
    EXPECT_EQ(text->stats().glyphsRasterized, rasterized + 1);
    // Two drawers that both saw the old versions each get the new glyph's rows, and only those: asking does not
    // clear anything for the other.
    const std::vector<TextAtlasPage_t> after = text->atlasPages();
    for (int drawer = 0; drawer < 2; ++drawer) {
        uint32_t changedPages = 0;
        for (uint32_t i = 0; i < after.size(); ++i) {
            const TextAtlasRows_t rows = text->changedRows(i, i < pages.size() ? pages[i].version : 0);
            changedPages += rows.height > 0 ? 1 : 0;
            if (i < pages.size() && rows.height > 0) {
                EXPECT_LT(rows.height, after[i].height) << "one glyph does not dirty a whole page";
            }
        }
        EXPECT_EQ(changedPages, 1u);
    }

    // Deterministic: the same glyphs give the same pixels (whether jobs ran on one worker or many).
    std::vector<std::vector<std::byte>> firstPixels;
    for (const TextAtlasPage_t& page : after) {
        firstPixels.emplace_back(page.pixels.begin(), page.pixels.end());
    }
    text->clearAtlas();
    EXPECT_EQ(text->stats().atlasGeneration, generation + 1);
    EXPECT_EQ(text->stats().pages, 0u);
    (void)text->layout(fonts.sans, alphabet, options);
    (void)text->layout(fonts.sans, "@", options);
    const std::vector<TextAtlasPage_t> again = text->atlasPages();
    ASSERT_EQ(again.size(), firstPixels.size());
    for (std::size_t i = 0; i < again.size(); ++i) {
        EXPECT_TRUE(std::ranges::equal(again[i].pixels, firstPixels[i])) << "page " << i;
    }

    text->bindVars(nullptr);  // the instance is shared by every test
    text->clearAtlas();
}

TEST_F(Text, SdfAndBitmapGlyphsLiveOnTheirOwnPages) {
    LayoutOptions_t options = layoutOptions(0.0f);
    options.shape.size = 48.0f;
    const TextLayout_t bitmap = text->layout(fonts.sans, "A", options);
    const TextLayout_t sdf = text->layout(fonts.sdfSans, "A", options);
    ASSERT_EQ(bitmap.quads.size(), 1u);
    ASSERT_EQ(sdf.quads.size(), 1u);
    const std::vector<TextAtlasPage_t> pages = text->atlasPages();
    ASSERT_LT(bitmap.quads[0].page, pages.size());
    ASSERT_LT(sdf.quads[0].page, pages.size());
    EXPECT_NE(bitmap.quads[0].page, sdf.quads[0].page);
    EXPECT_EQ(pages[bitmap.quads[0].page].raster, EGlyphRaster::kBitmap);
    const TextAtlasPage_t& sdfPage = pages[sdf.quads[0].page];
    EXPECT_EQ(sdfPage.raster, EGlyphRaster::kSdf);
    EXPECT_GT(sdfPage.sdfSpread, 0.0f);
    EXPECT_GT(sdf.quads[0].rect.width, bitmap.quads[0].rect.width) << "the SDF bitmap carries its spread around the outline";

    // One SDF glyph serves every size: twice the size, twice the quad, the same atlas spot.
    options.shape.size = 96.0f;
    const uint32_t rasterized = text->stats().glyphsRasterized;
    const TextLayout_t large = text->layout(fonts.sdfSans, "A", options);
    ASSERT_EQ(large.quads.size(), 1u);
    EXPECT_EQ(text->stats().glyphsRasterized, rasterized);
    EXPECT_NEAR(large.quads[0].rect.width, sdf.quads[0].rect.width * 2.0f, kNear);
    EXPECT_NEAR(large.quads[0].uv.x, sdf.quads[0].uv.x, kNear);
}

}  // namespace
