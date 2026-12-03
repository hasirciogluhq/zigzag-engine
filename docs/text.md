# Text (`text.dll`, `Text001`)

Fonts and text for every other module: font loading, fallback chains, shaping, line breaking, measuring, caret geometry and the glyph atlas. It has no GPU and no window. It returns positioned glyph quads and one-channel atlas pages, and the caller draws them (`draw2d`). Interface: `src/engine/interface/i_text.hpp`. Implementation: `src/engine/text/`.

Libraries inside it, none of which appears in the interface: **FreeType** (rasterizing, also its SDF renderer), **HarfBuzz** (shaping: kerning, ligatures, marks, Arabic joining), **SheenBidi** (bidirectional text).

Every text in the engine comes from here: the GUI, 2D text in `render2d`, and world-space text in `render` (`IRenderer::submitText`).

## How to use it

```cpp
auto* text = module.getInterface<zigzag::IText>(zigzag::kTextInterface);
text->bindVars(vars);                                                    // optional: the text_* variables

zigzag::FontId_t latin = text->loadFontFile("fonts/DejaVuSans.ttf");     // through files.dll
zigzag::FontId_t world = text->loadFontFile("fonts/DejaVuSans.ttf", {.raster = zigzag::EGlyphRaster::kSdf});
const zigzag::FontId_t chain[] = {latin, cjk, emoji};
zigzag::FamilyId_t ui = text->createFamily(chain);                       // fallback order

zigzag::LayoutOptions_t options;
options.shape.size = 16.0f;                                              // pixels per em
options.maxWidth = 240.0f;
options.wrap = zigzag::ETextWrap::kWord;
options.align = zigzag::ETextAlignment::kCenter;
options.ellipsis = true;
options.maxLines = 2;
zigzag::TextLayout_t layout = text->layout(ui, "Merhaba dünya", options);
```

### Drawing a layout with draw2d

1. For every `TextAtlasPage_t` in `text->atlasPages()`: if you have no texture for that index yet, or the size differs, create one (`EDraw2DFormat::kR8`, `page.pixels`) and remember `page.version`. Otherwise ask `text->changedRows(index, rememberedVersion)`; if `rows.height > 0`, call `updateTexture(texture, 0, rows.y, page.width, rows.height, rowPixels(page, rows))`, then remember `page.version`.
2. For every `GlyphQuad_t`: a quad at `origin + quad.rect` with `quad.uv` on the page `quad.page`. The mode comes from the page: `kBitmap` → `EDraw2DMode::kAlpha`, `kSdf` → `EDraw2DMode::kSdf`. The vertex colour is the text colour. `quad.byteIndex` says which part of the string a glyph belongs to (colour spans).
3. When `stats().atlasGeneration` changes (`clearAtlas()`), drop every page texture.

Bitmap quads are already placed on whole pixels, so draw them at an integer origin. SDF quads are not rounded: they scale.

## What it gives

| Need | Use |
| --- | --- |
| Fonts | `loadFont(bytes, {faceIndex, raster})`, `loadFontFile(path, ...)` → `FontId_t` (0 = error, `lastError()`); `metrics(font)` in font units (`unitsPerEm`, `ascent`, `descent`, `lineGap`, `lineHeight`, names); `fontUnitsToPixels`; `hasGlyph(font, codepoint)` |
| Fallback | `createFamily({fonts...})`: each character takes the first font that has it; combining marks, ZWJ / ZWNJ and variation selectors stay with the character before them. The first font gives the line metrics. |
| Shaping | `shape(family, utf8, {size, direction, language, features})` → runs in visual order (font, bidi level, byte range, glyphs with x / y offset / advance) |
| Layout | `layout(family, utf8, options)` → lines (byte range, x after alignment, y, width, height, baseline), glyph quads, clusters; `measure(...)` gives the same size without rasterizing |
| Text input | `caret(layout, byte)`, `hitTest(layout, point)`, `selectionRects(layout, start, end)`, `nextCaretStop` / `previousCaretStop` |
| Atlas | `atlasPages()`, `changedRows()`, `clearAtlas()` |
| Numbers | `stats()`: fonts, families, glyphs cached / rasterized, pages, atlas generation, shape cache entries / hits / misses |

Coordinates are pixels with the origin at the top-left of the text box and +y down. Byte indices count bytes of the utf8 string that was passed in. Invalid utf8 bytes are shaped as U+FFFD, one byte each.

## How it works

- **Paragraphs.** `layout` splits the text at `'\n'` (a `"\r\n"` counts as one break). Each paragraph is shaped on its own and gets its own base direction with `kAuto`. `shape()` does not split: `'\n'` is shaped like any other character.
- **Shaping** of one paragraph: SheenBidi gives a bidi level per byte (pure ASCII without `kRtl` skips it). The paragraph is then cut into items that share a level, a script (common and inherited characters take the script around them) and a font (fallback). HarfBuzz shapes each item with the paragraph as context. Positions are kept in em, so a result serves every size.
- **Shape cache.** Key: family, direction, language, features and the paragraph text. The size is not part of it, so laying out the same label at two sizes shapes it once. When `text_shape_cache` entries are reached, the cache is emptied.
- **Line breaking** is greedy over HarfBuzz clusters. `kWord` breaks after spaces, after a hyphen and around CJK ideographs (never before CJK punctuation). A word wider than the line breaks between clusters. `kCharacter` breaks anywhere. Trailing spaces hang: they do not count toward the line width. This is a simplification of Unicode line breaking (UAX #14), and good enough for UI text.
- **Ellipsis.** When `maxLines` drops lines, or a `kNone` line is wider than `maxWidth`, the last kept line loses clusters from its end until it and `…` fit. `...` is used when no font of the family has U+2026. The ellipsis glyphs point at the byte where the text was cut, and `truncated` is set.
- **Visual order.** Per line, trailing spaces take the paragraph level (bidi rule L1), then runs are reversed from the highest level down to the lowest odd one (rule L2). Right-to-left HarfBuzz output is already in visual order.
- **Alignment** happens inside `maxWidth`, or inside the widest line when `maxWidth` is 0. `kJustify` spreads the leftover width over the inner spaces of every wrapped line. The last line of a paragraph, a line with an ellipsis and a line without spaces stay left.
- **Line metrics:** the line height is `options.lineHeight`, or the first font's `lineHeight` at the size. The baseline sits at `top + (lineHeight - (ascent - descent)) / 2 + ascent`.

## Carets

The layout carries `clusters` in byte order: the byte range, the left and right edge on screen, the line, and whether it is right-to-left. A cluster is the smallest piece a caret moves over: a grapheme with its combining marks. A ligature (`fi`, `ffi`) is a single cluster, so the caret cannot stop inside it ("as far as HarfBuzz clusters allow").

- `caret(byte)`: the leading edge of the cluster at that byte (left edge for left-to-right, right edge for right-to-left). Past a line's last cluster: its trailing edge. At a soft line break the caret starts the next line. On an empty line it sits at the line's start.
- `hitTest(point)`: picks the line by y (clamped), then the cluster under x. The left or right half picks the stop before or after the cluster, mirrored for right-to-left. Left or right of all clusters: the nearest edge.
- `selectionRects(start, end)`: one rectangle per cluster in range, merged where they touch on a line, so mixed-direction text may give several per line.
- `nextCaretStop` / `previousCaretStop`: the next or previous byte among cluster starts and ends, line starts and the text end.

These five only read the layout they are given and are safe from any thread.

## Glyph atlas

- Pages are square (`text_atlas_page_size`, default 1024), one byte per pixel, rows top to bottom. Every glyph has one empty pixel to its right and below it. Glyphs are packed on shelves. When no page of the right kind has room, a new page is added. A page's size never changes, so UVs stay valid. When the atlas grows, it gains pages.
- **Bitmap** glyphs are rasterized at the exact size asked for (26.6 fixed point), with light hinting. Each size is its own glyph.
- **SDF** glyphs are rasterized once at `text_sdf_size` (default 48) with FreeType's SDF renderer, spread `text_sdf_spread` (default 8). They are scaled to any size: 128 is the outline, values above it are inside. A page holds one kind only.
- **Changed rows.** Several drawers share the atlas (gui, render2d, render), so there is no shared "dirty" mark to clear. Every write raises the page's `version`; a drawer remembers the version it uploaded and asks `changedRows(page, thatVersion)`, which answers whole rows (full width), so `rowPixels(page, rows)` is one contiguous range to upload as is. Versions never restart, so after `clearAtlas()` a drawer is handed the whole new page.
- **Rasterizing happens in the call** that needs the glyph (`layout`). The returned quads work at once, with no frame of delay. Missing glyphs are collected in first-use order. With 32 or more, they are rasterized as jobs on `threads.dll` (`threading::forEach`, 16 glyphs per job, each job with its own FreeType library and faces). Fewer are done on the calling thread. Packing always happens in first-use order afterwards, so the pixels are the same with one worker or many.
- `clearAtlas()` drops every glyph and page and raises `atlasGeneration`. Quads made before it are invalid.

## Threads

Every call is for the main thread, except the five caret / selection functions (above). The module never starts a thread. Jobs come from `threads.dll`, and without it everything runs on the calling thread.

## Variables

| Name | Default | Meaning |
| --- | --- | --- |
| `text_atlas_page_size` | 1024 | Side of a new atlas page (64–8192) |
| `text_sdf_size` | 48 | Pixel size SDF glyphs are rasterized at |
| `text_sdf_spread` | 8 | SDF distance range in atlas pixels |
| `text_shape_cache` | 4096 | Shaped paragraphs kept (0 = no cache) |

Changes apply to pages and glyphs made later. `bindVars(nullptr)` returns to the defaults.

## Tests

`src/tests/e2e/text_test.cpp` needs no display. It covers: metrics of `assets/fonts/DejaVuSans.ttf`; kerning and ligatures changing advances; Turkish İ ı and combining marks; fallback; wrapping, alignment, justify, ellipsis and max lines against known numbers; caret and hit-test round trips; right-to-left runs and carets; the atlas growing with dirty rows and deterministic pixels; the shape cache; SDF and bitmap pages. Fallback uses `assets/fonts/DejaVuSansAscii.ttf`: DejaVu Sans cut down to U+0020–U+007E with `hb-subset` (same licence as DejaVu Sans), so the full font must supply every other letter.

## Limits today

- Line breaking is not full UAX #14, and there is no hyphenation.
- A paragraph is shaped once and then cut into lines. A ligature or kerning pair across a line break is not reshaped.
- Line metrics come from the first font of a family. A fallback font with taller glyphs does not grow the line.
- Vertical text, colour fonts (emoji bitmaps / COLR) and variable font axes are not supported. Only scalable outline fonts are.
- Fonts cannot be unloaded. They live until the module exits.
