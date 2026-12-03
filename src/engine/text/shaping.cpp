#include "engine/text/shaping.hpp"

#include <algorithm>
#include <string>

#include <SheenBidi/SheenBidi.h>

namespace zigzag::text {
namespace {

constexpr char32_t kReplacement = 0xFFFD;

struct Codepoint_t {
    char32_t value = 0;
    uint32_t offset = 0;
    uint32_t length = 1;
};

// A run of codepoints shaped in one HarfBuzz call.
struct Item_t {
    uint32_t start = 0;
    uint32_t end = 0;
    uint8_t level = 0;
    hb_script_t script = HB_SCRIPT_COMMON;
    std::size_t font = 0;  // index into the family
};

// One codepoint at offset; invalid or truncated sequences give U+FFFD of one byte.
Codepoint_t decodeOne(std::string_view text, uint32_t offset) {
    const auto byte = [&](uint32_t i) { return static_cast<uint8_t>(text[i]); };
    const uint8_t lead = byte(offset);
    if (lead < 0x80) {
        return {lead, offset, 1};
    }
    uint32_t length = 0;
    char32_t value = 0;
    char32_t minimum = 0;
    if ((lead & 0xE0) == 0xC0) {
        length = 2, value = lead & 0x1F, minimum = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3, value = lead & 0x0F, minimum = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4, value = lead & 0x07, minimum = 0x10000;
    } else {
        return {kReplacement, offset, 1};
    }
    if (offset + length > text.size()) {
        return {kReplacement, offset, 1};
    }
    for (uint32_t i = 1; i < length; ++i) {
        const uint8_t next = byte(offset + i);
        if ((next & 0xC0) != 0x80) {
            return {kReplacement, offset, 1};
        }
        value = (value << 6) | (next & 0x3F);
    }
    if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
        return {kReplacement, offset, 1};
    }
    return {value, offset, length};
}

std::vector<Codepoint_t> decode(std::string_view text) {
    std::vector<Codepoint_t> codepoints;
    codepoints.reserve(text.size());
    for (uint32_t offset = 0; offset < text.size();) {
        codepoints.push_back(decodeOne(text, offset));
        offset += codepoints.back().length;
    }
    return codepoints;
}

// Bidi level per byte (SheenBidi works on the utf8 directly). Pure ASCII without kRtl is all level 0.
std::vector<uint8_t> bidiLevels(std::string_view text, ETextDirection direction, uint8_t& baseLevel) {
    baseLevel = direction == ETextDirection::kRtl ? 1 : 0;
    std::vector<uint8_t> levels(text.size(), baseLevel);
    const bool ascii = std::ranges::all_of(text, [](char c) { return static_cast<uint8_t>(c) < 0x80; });
    if (text.empty() || (ascii && direction != ETextDirection::kRtl)) {
        return levels;
    }
    const SBCodepointSequence sequence{SBStringEncodingUTF8, text.data(), text.size()};
    SBAlgorithmRef algorithm = SBAlgorithmCreate(&sequence);
    const SBLevel requested = direction == ETextDirection::kLtr ? 0 : direction == ETextDirection::kRtl ? 1 : SBLevelDefaultLTR;
    bool first = true;
    for (SBUInteger offset = 0; offset < text.size();) {
        SBParagraphRef paragraph = SBAlgorithmCreateParagraph(algorithm, offset, text.size() - offset, requested);
        if (paragraph == nullptr) {
            break;
        }
        const SBUInteger length = SBParagraphGetLength(paragraph);
        const SBLevel* paragraphLevels = SBParagraphGetLevelsPtr(paragraph);
        std::copy_n(paragraphLevels, length, levels.begin() + static_cast<std::ptrdiff_t>(offset));
        if (first) {
            baseLevel = SBParagraphGetBaseLevel(paragraph);
            first = false;
        }
        SBParagraphRelease(paragraph);
        if (length == 0) {
            break;
        }
        offset += length;
    }
    SBAlgorithmRelease(algorithm);
    return levels;
}

// Characters that stay in the font of the character before them.
bool followsPrevious(char32_t cp) {
    const hb_unicode_general_category_t category = hb_unicode_general_category(hb_unicode_funcs_get_default(), cp);
    return category == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK || category == HB_UNICODE_GENERAL_CATEGORY_ENCLOSING_MARK ||
           category == HB_UNICODE_GENERAL_CATEGORY_SPACING_MARK || cp == 0x200C || cp == 0x200D ||
           (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xE0100 && cp <= 0xE01EF);
}

std::size_t pickFont(char32_t cp, std::span<const ShapeFont_t> fonts) {
    for (std::size_t i = 0; i < fonts.size(); ++i) {
        hb_codepoint_t glyph = 0;
        if (hb_font_get_nominal_glyph(fonts[i].font, cp, &glyph) != 0) {
            return i;
        }
    }
    return 0;
}

// Common / inherited characters take the script around them.
std::vector<hb_script_t> scripts(const std::vector<Codepoint_t>& codepoints) {
    std::vector<hb_script_t> result(codepoints.size(), HB_SCRIPT_COMMON);
    hb_script_t current = HB_SCRIPT_INVALID;
    for (std::size_t i = 0; i < codepoints.size(); ++i) {
        const hb_script_t script = hb_unicode_script(hb_unicode_funcs_get_default(), codepoints[i].value);
        const bool weak = script == HB_SCRIPT_COMMON || script == HB_SCRIPT_INHERITED || script == HB_SCRIPT_UNKNOWN;
        if (!weak) {
            if (current == HB_SCRIPT_INVALID) {
                std::fill_n(result.begin(), i, script);  // leading weak characters
            }
            current = script;
        }
        result[i] = current == HB_SCRIPT_INVALID ? HB_SCRIPT_COMMON : current;
    }
    return result;
}

std::vector<Item_t> itemize(const std::vector<Codepoint_t>& codepoints, const std::vector<uint8_t>& levels,
                            std::span<const ShapeFont_t> fonts) {
    const std::vector<hb_script_t> scriptOf = scripts(codepoints);
    std::vector<Item_t> items;
    std::size_t font = 0;
    for (std::size_t i = 0; i < codepoints.size(); ++i) {
        const Codepoint_t& cp = codepoints[i];
        if (i == 0 || !followsPrevious(cp.value)) {
            font = pickFont(cp.value, fonts);
        }
        const uint8_t level = levels[cp.offset];
        Item_t* last = items.empty() ? nullptr : &items.back();
        if (last != nullptr && last->level == level && last->script == scriptOf[i] && last->font == font) {
            last->end = cp.offset + cp.length;
        } else {
            items.push_back({cp.offset, cp.offset + cp.length, level, scriptOf[i], font});
        }
    }
    return items;
}

std::vector<hb_feature_t> parseFeatures(const std::vector<std::string>& features) {
    std::vector<hb_feature_t> result;
    for (const std::string& text : features) {
        hb_feature_t feature{};
        if (hb_feature_from_string(text.data(), static_cast<int>(text.size()), &feature) != 0) {
            result.push_back(feature);
        }
    }
    return result;
}

bool isSpace(char32_t cp) {
    return cp == ' ' || cp == '\t' || cp == 0x3000 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200B && cp != 0x2007) ||
           cp == 0x205F;
}

bool isCjk(char32_t cp) {
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0x20000 && cp <= 0x3FFFF);
}

// CJK punctuation and full-width forms never start a line.
bool noBreakBefore(char32_t cp) {
    return (cp >= 0x3000 && cp <= 0x303F) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

// Index of the codepoint that starts at or contains byte.
std::size_t codepointAt(const std::vector<Codepoint_t>& codepoints, uint32_t byte) {
    const auto it = std::ranges::upper_bound(codepoints, byte, {}, &Codepoint_t::offset);
    return static_cast<std::size_t>(std::distance(codepoints.begin(), it)) - 1;
}

void markBreaks(Paragraph_t& paragraph, const std::vector<Codepoint_t>& codepoints) {
    std::vector<Cluster_t>& clusters = paragraph.clusters;
    for (Cluster_t& cluster : clusters) {
        cluster.space = true;
        for (std::size_t i = codepointAt(codepoints, cluster.start); i < codepoints.size() && codepoints[i].offset < cluster.end; ++i) {
            cluster.space = cluster.space && isSpace(codepoints[i].value);
        }
    }
    for (std::size_t c = 0; c + 1 < clusters.size(); ++c) {
        const char32_t last = codepoints[codepointAt(codepoints, clusters[c].end - 1)].value;
        const char32_t next = codepoints[codepointAt(codepoints, clusters[c + 1].start)].value;
        const bool afterSpace = clusters[c].space && !clusters[c + 1].space;
        const bool afterHyphen = (last == '-' || last == 0x2010 || last == 0x2013) && c > 0 && !clusters[c + 1].space;
        const bool aroundCjk = (isCjk(last) || isCjk(next)) && !noBreakBefore(next) && !clusters[c + 1].space;
        clusters[c].breakAfter = afterSpace || afterHyphen || aroundCjk;
    }
}

// Shapes one item and appends its clusters (logical order) and glyphs.
void shapeItem(std::string_view text, const Item_t& item, const ShapeFont_t& font, hb_buffer_t* buffer, hb_language_t language,
               const std::vector<hb_feature_t>& features, Paragraph_t& paragraph) {
    hb_buffer_clear_contents(buffer);
    hb_buffer_add_utf8(buffer, text.data(), static_cast<int>(text.size()), item.start, static_cast<int>(item.end - item.start));
    const bool rtl = (item.level & 1) != 0;
    hb_buffer_set_direction(buffer, rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
    hb_buffer_set_script(buffer, item.script);
    hb_buffer_set_language(buffer, language);
    hb_shape(font.font, buffer, features.data(), static_cast<unsigned>(features.size()));

    unsigned count = 0;
    const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buffer, &count);
    const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buffer, &count);

    // Groups of glyphs with one cluster value, in output (visual) order.
    struct Group_t {
        uint32_t cluster;
        unsigned first;
        unsigned count;
    };
    std::vector<Group_t> groups;
    for (unsigned i = 0; i < count; ++i) {
        if (groups.empty() || groups.back().cluster != infos[i].cluster) {
            groups.push_back({infos[i].cluster, i, 0});
        }
        ++groups.back().count;
    }
    if (rtl) {
        std::ranges::reverse(groups);  // logical order
    }
    for (std::size_t g = 0; g < groups.size(); ++g) {
        Cluster_t cluster;
        cluster.start = groups[g].cluster;
        cluster.end = g + 1 < groups.size() ? groups[g + 1].cluster : item.end;
        cluster.level = item.level;
        cluster.firstGlyph = static_cast<uint32_t>(paragraph.glyphs.size());
        cluster.glyphCount = groups[g].count;
        for (unsigned i = groups[g].first; i < groups[g].first + groups[g].count; ++i) {
            Glyph_t glyph;
            glyph.font = font.id;
            glyph.glyph = infos[i].codepoint;
            glyph.advance = static_cast<float>(positions[i].x_advance) / font.unitsPerEm;
            glyph.offsetX = static_cast<float>(positions[i].x_offset) / font.unitsPerEm;
            glyph.offsetY = -static_cast<float>(positions[i].y_offset) / font.unitsPerEm;
            cluster.advance += glyph.advance;
            paragraph.glyphs.push_back(glyph);
        }
        paragraph.clusters.push_back(cluster);
    }
}

}  // namespace

Paragraph_t shapeParagraph(std::string_view text, std::span<const ShapeFont_t> fonts, const ShapeOptions_t& options) {
    Paragraph_t paragraph;
    const std::vector<uint8_t> levels = bidiLevels(text, options.direction, paragraph.baseLevel);
    if (text.empty() || fonts.empty()) {
        return paragraph;
    }
    const std::vector<Codepoint_t> codepoints = decode(text);
    const std::vector<hb_feature_t> features = parseFeatures(options.features);
    const hb_language_t language = options.language.empty()
                                       ? HB_LANGUAGE_INVALID
                                       : hb_language_from_string(options.language.data(), static_cast<int>(options.language.size()));
    hb_buffer_t* buffer = hb_buffer_create();
    for (const Item_t& item : itemize(codepoints, levels, fonts)) {
        shapeItem(text, item, fonts[item.font], buffer, language, features, paragraph);
    }
    hb_buffer_destroy(buffer);
    markBreaks(paragraph, codepoints);
    return paragraph;
}

}  // namespace zigzag::text
