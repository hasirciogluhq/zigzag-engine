// Sprites, nine-slices, sorting, culling and the world list of a camera.
#include "engine/render2d/renderer2d.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace zigzag {

namespace {

// Picture pixels (top-left origin, y down) -> world: around the pivot, scaled, flipped, turned, moved.
struct Placement_t {
    glm::vec2 position{0.0f};
    glm::vec2 pivot{0.0f};     // picture pixels
    glm::vec2 scale{1.0f};     // world units per picture pixel
    float ySign = -1.0f;
    float cosine = 1.0f;
    float sine = 0.0f;
    bool flipX = false;
    bool flipY = false;

    [[nodiscard]] glm::vec2 operator()(glm::vec2 pixel) const {
        glm::vec2 local = (pixel - pivot) * scale;
        local.y *= ySign;
        if (flipX) {
            local.x = -local.x;
        }
        if (flipY) {
            local.y = -local.y;
        }
        return position + glm::vec2{cosine * local.x - sine * local.y, sine * local.x + cosine * local.y};
    }
};

// The largest distance from the pivot to a corner of the picture: a bound that holds for any rotation and flip.
[[nodiscard]] float reach(glm::vec2 size, glm::vec2 pivot) {
    const glm::vec2 far = glm::max(glm::abs(pivot), glm::abs(size - pivot));
    return glm::length(far);
}

}  // namespace

// --- submit ---

uint32_t CRenderer2D::parallaxKey(glm::vec2 parallax) {
    for (uint32_t i = 0; i < m_parallaxKeys.size(); ++i) {
        if (m_parallaxKeys[i] == parallax) {
            return i;
        }
    }
    m_parallaxKeys.push_back(parallax);
    return static_cast<uint32_t>(m_parallaxKeys.size() - 1);
}

const Layer2D_t& CRenderer2D::layerSettings(int32_t layer) const {
    static const Layer2D_t kDefault;
    const auto found = m_layers.find(layer);
    return found == m_layers.end() ? kDefault : found->second;
}

void CRenderer2D::addItem(Item_t item) {
    item.parallax = parallaxKey(layerSettings(item.layer).parallax);
    item.sequence = m_sequence++;
    m_items.push_back(item);
}

bool CRenderer2D::spriteSource(const Sprite2D_t& sprite, Source_t& source) {
    if (sprite.atlas.generation != 0) {
        const AtlasEntry_t* atlas = m_atlases.find(sprite.atlas.index, sprite.atlas.generation);
        const Texture_t* texture = atlas != nullptr ? m_textures.find(atlas->texture.index, atlas->texture.generation) : nullptr;
        if (texture == nullptr || sprite.frame >= atlas->frames.size()) {
            return false;
        }
        const AtlasFrame_t& frame = atlas->frames[sprite.frame];
        const glm::vec2 stored{static_cast<float>(frame.rect.width), static_cast<float>(frame.rect.height)};
        const glm::vec2 drawn = frame.rotated ? glm::vec2{stored.y, stored.x} : stored;
        source = {.texture = texture->id,
                  .textureSize = texture->size,
                  .rect = frame.rect,
                  .rotated = frame.rotated,
                  .sourceSize = frame.sourceSize.x > 0 && frame.sourceSize.y > 0 ? glm::vec2{frame.sourceSize} : drawn,
                  .offset = glm::vec2{frame.offset},
                  .pivot = frame.pivot};
        return true;
    }
    if (sprite.texture.generation != 0) {
        const Texture_t* texture = m_textures.find(sprite.texture.index, sprite.texture.generation);
        if (texture == nullptr) {
            return false;
        }
        source = {.texture = texture->id,
                  .textureSize = texture->size,
                  .rect = {0, 0, static_cast<int32_t>(texture->size.x), static_cast<int32_t>(texture->size.y)},
                  .sourceSize = texture->size};
        return true;
    }
    // A plain square of one world unit: draw2d's white texture.
    source = {.sourceSize = glm::vec2{m_pixelsPerUnit}};
    return true;
}

void CRenderer2D::submitSprite(const Sprite2D_t& sprite) {
    Source_t source;
    if (!m_inFrame || !spriteSource(sprite, source)) {
        return;
    }
    const glm::vec2 pivot = (sprite.framePivot ? source.pivot : sprite.pivot) * source.sourceSize;
    const float radius = reach(source.sourceSize, pivot) * std::max(std::abs(sprite.scale.x), std::abs(sprite.scale.y)) / m_pixelsPerUnit;
    m_sprites.push_back(sprite);
    addItem({.kind = EItem::kSprite,
             .index = static_cast<uint32_t>(m_sprites.size() - 1),
             .layer = sprite.layer,
             .order = sprite.order,
             .y = sprite.position.y,
             .bounds = math2d::rectFromCenter(sprite.position, glm::vec2{radius})});
}

void CRenderer2D::submitSprites(std::span<const Sprite2D_t> sprites) {
    for (const Sprite2D_t& sprite : sprites) {
        submitSprite(sprite);
    }
}

void CRenderer2D::submitNineSlice(const NineSlice2D_t& nineSlice) {
    Source_t source;
    if (!m_inFrame || !spriteSource(nineSlice.sprite, source)) {
        return;
    }
    const float radius = glm::length(nineSlice.size);  // the pivot lies inside the box
    m_nineSlices.push_back(nineSlice);
    addItem({.kind = EItem::kNineSlice,
             .index = static_cast<uint32_t>(m_nineSlices.size() - 1),
             .layer = nineSlice.sprite.layer,
             .order = nineSlice.sprite.order,
             .y = nineSlice.sprite.position.y,
             .bounds = math2d::rectFromCenter(nineSlice.sprite.position, glm::vec2{radius})});
}

// --- culling: every item is a dynamic box in the visibility world (slot i holds item i), one view per camera and
// parallax factor ---

void CRenderer2D::cull() {
    const std::size_t count = m_items.size();
    const bool culling = m_visibility != nullptr && variable(kVarCull, true);
    m_visible.assign(m_cameras.size(), std::vector<uint8_t>(count, culling ? 0 : 1));
    if (!culling || count == 0 || m_cameras.empty()) {
        return;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const math2d::Rect_t& rect = m_items[i].bounds;
        const Bounds_t bounds{.min = {rect.min, 0.5f}, .max = {rect.max, 0.5f}};
        if (i < m_handles.size()) {
            if (!m_visibility->move(m_handles[i], bounds)) {
                m_handles[i] = m_visibility->add(bounds, {.flags = kVisibilityDynamic, .userData = i});
            }
        } else {
            m_handles.push_back(m_visibility->add(bounds, {.flags = kVisibilityDynamic, .userData = i}));
        }
    }
    while (m_handles.size() > count) {
        m_visibility->remove(m_handles.back());
        m_handles.pop_back();
    }

    std::vector<VisibilityView_t> views;
    std::vector<std::pair<uint32_t, uint32_t>> owners;  // camera, parallax key
    for (uint32_t c = 0; c < m_cameras.size(); ++c) {
        Draw2DRect_t rect;
        const CCamera2D camera = viewCamera(c, rect);
        const glm::vec2 eye = camera.eye();
        for (uint32_t k = 0; k < m_parallaxKeys.size(); ++k) {
            const glm::vec2 shift = eye * (1.0f - m_parallaxKeys[k]);
            views.push_back({.viewProjection = camera.viewProjection() * glm::translate(glm::mat4{1.0f}, glm::vec3{shift, 0.0f}),
                             .eye = {eye, 0.5f}});
            owners.emplace_back(c, k);
        }
    }
    std::vector<std::vector<VisibleItem_t>> results;
    m_visibility->cull(views, results);
    for (std::size_t v = 0; v < results.size() && v < owners.size(); ++v) {
        const auto [camera, key] = owners[v];
        for (const VisibleItem_t& visible : results[v]) {
            if (visible.userData < count && m_items[visible.userData].parallax == key) {
                m_visible[camera][visible.userData] = 1;
            }
        }
    }
}

// --- sorting: layer, order, y (in ySort layers), submission ---

std::vector<uint32_t> CRenderer2D::sortedItems(uint32_t camera, const ViewState_t& state) const {
    const uint32_t mask = m_cameras[camera].view.layerMask;
    std::vector<uint32_t> items;
    for (uint32_t i = 0; i < m_items.size(); ++i) {
        const Item_t& item = m_items[i];
        if (m_visible[camera][i] == 0 || (mask & (1u << (static_cast<uint32_t>(item.layer) & 31u))) == 0 ||
            !layerSettings(item.layer).visible) {
            continue;
        }
        items.push_back(i);
    }
    const bool yDown = state.camera.yDown();
    const auto key = [&](uint32_t index) {
        const Item_t& item = m_items[index];
        const float y = layerSettings(item.layer).ySort ? (yDown ? item.y : -item.y) : 0.0f;
        return std::make_tuple(item.layer, item.order, y, item.sequence, item.sub);
    };
    std::sort(items.begin(), items.end(), [&](uint32_t a, uint32_t b) { return key(a) < key(b); });
    return items;
}

void CRenderer2D::buildWorld(ListBuilder_t& builder, const std::vector<uint32_t>& items, const ViewState_t& state) {
    const std::size_t commandsBefore = builder.commands.size();
    const glm::vec2 eye = state.camera.eye();
    for (const uint32_t index : items) {
        const Item_t& item = m_items[index];
        const glm::vec2 shift = eye * (1.0f - m_parallaxKeys[item.parallax]);
        const glm::mat3x2 matrix = withShift(state.matrix, shift);
        switch (item.kind) {
            case EItem::kSprite:
                appendSprite(builder, m_sprites[item.index], state, matrix, shift);
                ++m_stats.spritesDrawn;
                break;
            case EItem::kNineSlice:
                appendNineSlice(builder, m_nineSlices[item.index], state, matrix, shift);
                ++m_stats.spritesDrawn;
                break;
            case EItem::kText:
                appendText(builder, m_texts[item.index], state, matrix);
                ++m_stats.spritesDrawn;
                break;
            case EItem::kChunk:
                appendChunk(builder, item, state, matrix);
                ++m_stats.visibleChunks;
                break;
        }
    }
    m_stats.batches += static_cast<uint32_t>(builder.commands.size() - commandsBefore);
}

// --- geometry ---

void CRenderer2D::appendSprite(ListBuilder_t& builder, const Sprite2D_t& sprite, const ViewState_t& state, const glm::mat3x2& matrix,
                               glm::vec2 shift) {
    Source_t source;
    if (!spriteSource(sprite, source)) {
        return;
    }
    glm::vec2 position = sprite.position;
    if (state.snap) {
        position = state.camera.snapToPixel(position + shift) - shift;
    }
    const Placement_t place{.position = position,
                            .pivot = (sprite.framePivot ? source.pivot : sprite.pivot) * source.sourceSize,
                            .scale = sprite.scale / m_pixelsPerUnit,
                            .ySign = state.ySign,
                            .cosine = std::cos(sprite.rotation),
                            .sine = std::sin(sprite.rotation),
                            .flipX = sprite.flipX,
                            .flipY = sprite.flipY};

    const PixelRect_t& r = source.rect;
    const glm::vec2 stored{static_cast<float>(r.width), static_cast<float>(r.height)};
    const glm::vec2 drawn = source.rotated ? glm::vec2{stored.y, stored.x} : stored;
    const glm::vec2 o = source.offset;
    // Sheet corners TL, TR, BR, BL; a frame stored turned 90 degrees clockwise shows TR, BR, BL, TL at TL, TR, BR, BL.
    const glm::vec2 t0 = glm::vec2{static_cast<float>(r.x), static_cast<float>(r.y)} / source.textureSize;
    const glm::vec2 t1 = glm::vec2{static_cast<float>(r.x + r.width), static_cast<float>(r.y + r.height)} / source.textureSize;
    std::array<glm::vec2, 4> uv{glm::vec2{t0.x, t0.y}, glm::vec2{t1.x, t0.y}, glm::vec2{t1.x, t1.y}, glm::vec2{t0.x, t1.y}};
    if (source.rotated) {
        uv = {uv[1], uv[2], uv[3], uv[0]};
    }
    const uint32_t color = packColor(sprite.color);
    builder.use(source.texture, EDraw2DMode::kColor, sprite.blend, matrix, state.scissor);
    builder.quad({Draw2DVertex_t{.position = place(o), .uv = uv[0], .color = color},
                  Draw2DVertex_t{.position = place(o + glm::vec2{drawn.x, 0.0f}), .uv = uv[1], .color = color},
                  Draw2DVertex_t{.position = place(o + drawn), .uv = uv[2], .color = color},
                  Draw2DVertex_t{.position = place(o + glm::vec2{0.0f, drawn.y}), .uv = uv[3], .color = color}});
}

// Nine quads: the border columns and rows keep their picture size (in world units), the middle stretches.
void CRenderer2D::appendNineSlice(ListBuilder_t& builder, const NineSlice2D_t& nineSlice, const ViewState_t& state,
                                  const glm::mat3x2& matrix, glm::vec2 shift) {
    const Sprite2D_t& sprite = nineSlice.sprite;
    Source_t source;
    if (!spriteSource(sprite, source)) {
        return;
    }
    if (source.rotated) {
        appendSprite(builder, sprite, state, matrix, shift);
        return;
    }
    const glm::vec2 size = glm::max(nineSlice.size, glm::vec2{0.0f}) * m_pixelsPerUnit;  // picture pixels
    const NineSlice_t& b = nineSlice.borders;
    glm::vec2 lead{static_cast<float>(b.left), static_cast<float>(b.top)};
    glm::vec2 trail{static_cast<float>(b.right), static_cast<float>(b.bottom)};
    for (int axis = 0; axis < 2; ++axis) {
        const float borders = lead[axis] + trail[axis];
        if (borders > size[axis] && borders > 0.0f) {
            const float f = size[axis] / borders;  // a box smaller than its borders shrinks them evenly
            lead[axis] *= f;
            trail[axis] *= f;
        }
    }
    const std::array<float, 4> xs{0.0f, lead.x, size.x - trail.x, size.x};
    const std::array<float, 4> ys{0.0f, lead.y, size.y - trail.y, size.y};
    const PixelRect_t& r = source.rect;
    const std::array<float, 4> us{static_cast<float>(r.x), static_cast<float>(r.x + b.left), static_cast<float>(r.x + r.width - b.right),
                                  static_cast<float>(r.x + r.width)};
    const std::array<float, 4> vs{static_cast<float>(r.y), static_cast<float>(r.y + b.top), static_cast<float>(r.y + r.height - b.bottom),
                                  static_cast<float>(r.y + r.height)};

    glm::vec2 position = sprite.position;
    if (state.snap) {
        position = state.camera.snapToPixel(position + shift) - shift;
    }
    const Placement_t place{.position = position,
                            .pivot = sprite.pivot * size,
                            .scale = glm::vec2{1.0f / m_pixelsPerUnit},
                            .ySign = state.ySign,
                            .cosine = std::cos(sprite.rotation),
                            .sine = std::sin(sprite.rotation),
                            .flipX = sprite.flipX,
                            .flipY = sprite.flipY};
    const uint32_t color = packColor(sprite.color);
    builder.use(source.texture, EDraw2DMode::kColor, sprite.blend, matrix, state.scissor);
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            if (xs[column + 1] <= xs[column] || ys[row + 1] <= ys[row]) {
                continue;
            }
            const glm::vec2 p0{xs[column], ys[row]};
            const glm::vec2 p1{xs[column + 1], ys[row + 1]};
            const glm::vec2 t0 = glm::vec2{us[column], vs[row]} / source.textureSize;
            const glm::vec2 t1 = glm::vec2{us[column + 1], vs[row + 1]} / source.textureSize;
            builder.quad({Draw2DVertex_t{.position = place(p0), .uv = t0, .color = color},
                          Draw2DVertex_t{.position = place({p1.x, p0.y}), .uv = {t1.x, t0.y}, .color = color},
                          Draw2DVertex_t{.position = place(p1), .uv = t1, .color = color},
                          Draw2DVertex_t{.position = place({p0.x, p1.y}), .uv = {t0.x, t1.y}, .color = color}});
        }
    }
}

}  // namespace zigzag
