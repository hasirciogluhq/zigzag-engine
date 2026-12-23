#include "engine/interface/create_interface.hpp"
#include "engine/interface/i_profiler.hpp"
#include "engine/render2d/renderer2d.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <glm/common.hpp>
#include <glm/mat2x2.hpp>

namespace zigzag {

namespace {

// The light falloff texture: one row per exponent (0.5, 1, 1.5 ... 4), u = distance / radius.
constexpr uint32_t kFalloffWidth = 256;
constexpr uint32_t kFalloffRows = 8;
constexpr uint32_t kLightSegments = 32;

[[nodiscard]] bool sameRect(const Draw2DRect_t& a, const Draw2DRect_t& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

}  // namespace

// --- shared helpers ---

void ListBuilder_t::clear() {
    vertices.clear();
    indices.clear();
    commands.clear();
}

void ListBuilder_t::use(Draw2DTexture_t texture, EDraw2DMode mode, EDraw2DBlend blend, const glm::mat3x2& transform,
                        const Draw2DRect_t& scissor) {
    if (!commands.empty()) {
        const Draw2DCommand_t& last = commands.back();
        if (last.texture == texture && last.mode == mode && last.blend == blend && last.transform == transform &&
            sameRect(last.scissor, scissor)) {
            return;
        }
    }
    commands.push_back(Draw2DCommand_t{.texture = texture,
                                       .mode = mode,
                                       .blend = blend,
                                       .scissor = scissor,
                                       .transform = transform,
                                       .firstIndex = static_cast<uint32_t>(indices.size())});
}

void ListBuilder_t::quad(const std::array<Draw2DVertex_t, 4>& corners) {
    const uint32_t base = static_cast<uint32_t>(vertices.size());
    vertices.insert(vertices.end(), corners.begin(), corners.end());
    for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
        indices.push_back(base + i);
    }
    commands.back().indexCount += 6;
}

void ListBuilder_t::mesh(std::span<const Draw2DVertex_t> meshVertices, std::span<const uint32_t> meshIndices) {
    const uint32_t base = static_cast<uint32_t>(vertices.size());
    vertices.insert(vertices.end(), meshVertices.begin(), meshVertices.end());
    for (const uint32_t index : meshIndices) {
        indices.push_back(base + index);
    }
    commands.back().indexCount += static_cast<uint32_t>(meshIndices.size());
}

Draw2DList_t ListBuilder_t::list() const {
    return {.vertices = vertices, .indices = indices, .commands = commands};
}

uint32_t packColor(const glm::vec4& color) {
    const glm::vec4 c = glm::clamp(color, 0.0f, 1.0f) * 255.0f + 0.5f;
    return packColor(static_cast<uint8_t>(c.r), static_cast<uint8_t>(c.g), static_cast<uint8_t>(c.b), static_cast<uint8_t>(c.a));
}

glm::mat3x2 compose(const glm::mat3x2& outer, const glm::mat3x2& inner) {
    const glm::mat2 a{outer[0], outer[1]};
    return {a * inner[0], a * inner[1], a * inner[2] + outer[2]};
}

glm::mat3x2 cameraMatrix(const CCamera2D& camera, glm::vec2 origin) {
    const glm::vec2 o = camera.worldToScreen({0.0f, 0.0f});
    return {camera.worldToScreen({1.0f, 0.0f}) - o, camera.worldToScreen({0.0f, 1.0f}) - o, o + origin};
}

glm::mat3x2 withShift(const glm::mat3x2& matrix, glm::vec2 shift) {
    const glm::mat2 a{matrix[0], matrix[1]};
    return {matrix[0], matrix[1], matrix[2] + a * shift};
}

// --- lifecycle ---

bool CRenderer2D::initialize(const Renderer2DDesc_t& desc) {
    shutdown();
    if (desc.graphics == nullptr || desc.draw2d == nullptr) {
        m_lastError = "render2d: initialize needs graphics and draw2d";
        return false;
    }
    m_lastError.clear();
    m_graphics = desc.graphics;
    m_draw2d = desc.draw2d;
    m_text = desc.text;
    m_visibilityFactory = desc.visibility;
    m_postFx = desc.postFx;
    m_vars = desc.vars;
    m_pixelsPerUnit = desc.pixelsPerUnit > 0.0f ? desc.pixelsPerUnit : 1.0f;
    m_chunkSize = static_cast<int32_t>(std::max(desc.chunkSize, 1u));
    if (m_visibilityFactory != nullptr) {
        m_visibility = m_visibilityFactory->createWorld();
    }
    if (m_vars != nullptr) {
        (void)m_vars->define({.name = kVarPixelPerfect,
                              .description = "render2d: snap cameras and sprites to whole pixels, integer zoom",
                              .defaultValue = false});
        (void)m_vars->define({.name = kVarDebugShapes, .description = "render2d: draw submitted debug shapes", .defaultValue = true});
        (void)m_vars->define({.name = kVarCull, .description = "render2d: cull sprites and tilemap chunks per camera", .defaultValue = true});
    }
    createFalloffTexture();
    return true;
}

void CRenderer2D::shutdown() {
    if (m_draw2d != nullptr) {
        for (auto& entry : m_maps.entries) {
            for (const Draw2DTexture_t texture : entry.value.tilesetTextures) {
                m_draw2d->destroyTexture(texture);
            }
        }
        for (auto& entry : m_textures.entries) {
            m_draw2d->destroyTexture(entry.value.id);
        }
        for (const PageTexture_t& page : m_pages) {
            m_draw2d->destroyTexture(page.id);
        }
        for (Targets_t& targets : m_targets) {
            destroyTargets(targets);
        }
        m_draw2d->destroyTexture(m_falloff);
    }
    if (m_visibilityFactory != nullptr && m_visibility != nullptr) {
        m_visibilityFactory->destroyWorld(m_visibility);
    }
    m_textures.clear();
    m_atlases.clear();
    m_maps.clear();
    m_fonts.clear();
    m_layers.clear();
    m_pages.clear();
    m_targets.clear();
    m_handles.clear();
    m_falloff = kNoDraw2DTexture;
    m_atlasGeneration = 0;
    m_visibility = nullptr;
    m_visibilityFactory = nullptr;
    m_graphics = nullptr;
    m_draw2d = nullptr;
    m_text = nullptr;
    m_postFx = nullptr;
    m_vars = nullptr;
    m_time = 0.0;
    m_stats = {};
    clearFrame();
    m_inFrame = false;
}

bool CRenderer2D::variable(const char* name, bool fallback) const {
    return m_vars != nullptr && m_vars->defined(name) ? m_vars->getBool(name) : fallback;
}

CCamera2D CRenderer2D::viewCamera(uint32_t index, Draw2DRect_t& rect) const {
    const Camera_t& entry = m_cameras[index];
    rect = entry.view.viewport;
    if (rect.width <= 0.0f || rect.height <= 0.0f) {
        rect = {.x = 0.0f, .y = 0.0f, .width = static_cast<float>(m_frame.width), .height = static_cast<float>(m_frame.height)};
    }
    CCamera2D camera = entry.camera;
    camera.setViewport({rect.width, rect.height});
    if (entry.view.pixelPerfect || variable(kVarPixelPerfect, false)) {
        camera.setPixelSnap(true);
    }
    return camera;
}

// --- resources ---

Texture2DId_t CRenderer2D::createTexture(const Image_t& image, EDraw2DFilter filter) {
    if (m_draw2d == nullptr || image.width == 0 || image.height == 0 ||
        image.pixels.size() != static_cast<std::size_t>(image.width) * image.height * 4) {
        m_lastError = "render2d: createTexture needs an initialized renderer and an RGBA8 image";
        return {};
    }
    const Draw2DTexture_t id = m_draw2d->createTexture(
        {.width = image.width, .height = image.height, .format = EDraw2DFormat::kRgba8, .filter = filter, .name = image.path},
        std::as_bytes(std::span(image.pixels)));
    if (id == kNoDraw2DTexture) {
        m_lastError = "render2d: " + m_draw2d->lastError();
        return {};
    }
    const auto [index, generation] = m_textures.add({.id = id, .size = {static_cast<float>(image.width), static_cast<float>(image.height)}});
    return {.index = index, .generation = generation};
}

void CRenderer2D::destroyTexture(Texture2DId_t texture) {
    if (const Texture_t* entry = m_textures.find(texture.index, texture.generation)) {
        m_draw2d->destroyTexture(entry->id);
        m_textures.remove(texture.index, texture.generation);
    }
}

Atlas2DId_t CRenderer2D::createAtlas(const Atlas_t& atlas, EDraw2DFilter filter) {
    if (atlas.image == nullptr) {
        m_lastError = "render2d: createAtlas: the atlas has no image";
        return {};
    }
    const Texture2DId_t texture = createTexture(*atlas.image, filter);
    if (!texture.valid()) {
        return {};
    }
    const auto [index, generation] = m_atlases.add({.texture = texture, .ownsTexture = true, .frames = atlas.frames});
    return {.index = index, .generation = generation};
}

Atlas2DId_t CRenderer2D::createAtlasFromTexture(Texture2DId_t texture, std::span<const AtlasFrame_t> frames) {
    if (m_textures.find(texture.index, texture.generation) == nullptr) {
        m_lastError = "render2d: createAtlasFromTexture: stale texture";
        return {};
    }
    const auto [index, generation] = m_atlases.add({.texture = texture, .frames = {frames.begin(), frames.end()}});
    return {.index = index, .generation = generation};
}

void CRenderer2D::destroyAtlas(Atlas2DId_t atlas) {
    if (const AtlasEntry_t* entry = m_atlases.find(atlas.index, atlas.generation)) {
        if (entry->ownsTexture) {
            destroyTexture(entry->texture);
        }
        m_atlases.remove(atlas.index, atlas.generation);
    }
}

Tilemap2DId_t CRenderer2D::createTilemap(const Tilemap_t& map, EDraw2DFilter filter) {
    if (m_draw2d == nullptr) {
        m_lastError = "render2d: createTilemap before initialize";
        return {};
    }
    MapEntry_t entry{.map = map};
    for (const Tileset_t& tileset : map.tilesets) {
        Draw2DTexture_t texture = kNoDraw2DTexture;
        if (tileset.image != nullptr && tileset.image->width > 0) {
            texture = m_draw2d->createTexture({.width = tileset.image->width,
                                               .height = tileset.image->height,
                                               .format = EDraw2DFormat::kRgba8,
                                               .filter = filter,
                                               .name = tileset.imagePath},
                                              std::as_bytes(std::span(tileset.image->pixels)));
        }
        entry.tilesetTextures.push_back(texture);
    }
    for (const MapLayer_t& layer : map.layers) {
        LayerChunks_t chunks;
        if (layer.type == ELayerType::kTiles && layer.size.x > 0 && layer.size.y > 0) {
            chunks.count = (layer.size + m_chunkSize - 1) / m_chunkSize;
            for (int32_t cy = 0; cy < chunks.count.y; ++cy) {
                for (int32_t cx = 0; cx < chunks.count.x; ++cx) {
                    chunks.chunks.push_back({.firstTile = glm::ivec2{cx, cy} * m_chunkSize});
                }
            }
        }
        entry.layers.push_back(std::move(chunks));
    }
    const auto [index, generation] = m_maps.add(std::move(entry));
    return {.index = index, .generation = generation};
}

void CRenderer2D::destroyTilemap(Tilemap2DId_t map) {
    if (const MapEntry_t* entry = m_maps.find(map.index, map.generation)) {
        for (const Draw2DTexture_t texture : entry->tilesetTextures) {
            m_draw2d->destroyTexture(texture);
        }
        m_maps.remove(map.index, map.generation);
    }
}

Font2DId_t CRenderer2D::createFont(FamilyId_t family, float sizePx) {
    if (family == kNoFamily || sizePx <= 0.0f) {
        m_lastError = "render2d: createFont needs a family and a size";
        return {};
    }
    const auto [index, generation] = m_fonts.add({.family = family, .size = sizePx});
    return {.index = index, .generation = generation};
}

void CRenderer2D::destroyFont(Font2DId_t font) {
    m_fonts.remove(font.index, font.generation);
}

void CRenderer2D::setLayer(int32_t layer, const Layer2D_t& settings) {
    m_layers[layer] = settings;
}

void CRenderer2D::update(float dt) {
    m_time += dt;
}

// --- frame ---

void CRenderer2D::beginFrame(const Frame2D_t& frame) {
    clearFrame();
    m_frame = frame;
    if (frame.time >= 0.0) {
        m_time = frame.time;
    }
    m_inFrame = true;
}

void CRenderer2D::setCamera(const CCamera2D& camera, const CameraView2D_t& view) {
    if (m_inFrame) {
        m_cameras.push_back({.camera = camera, .view = view});
    }
}

void CRenderer2D::submitLight(const Light2D_t& light) {
    if (m_inFrame && light.radius > 0.0f) {
        m_lights.push_back(light);
    }
}

void CRenderer2D::endFrame() {
    ZIGZAG_PROFILE_SCOPE("render2d frame");
    if (!m_inFrame) {
        return;
    }
    m_inFrame = false;
    m_stats = {.spritesSubmitted = static_cast<uint32_t>(m_items.size()), .cameras = static_cast<uint32_t>(m_cameras.size())};
    if (m_draw2d == nullptr || m_frame.width == 0 || m_frame.height == 0) {
        clearFrame();
        return;
    }
    uploadTextPages();
    prepareTilemaps(!m_cameras.empty() && m_cameras.front().camera.yDown());
    cull();
    for (uint32_t i = 0; i < m_cameras.size(); ++i) {
        drawCamera(i);
    }
    clearFrame();
}

void CRenderer2D::clearFrame() {
    m_cameras.clear();
    m_sprites.clear();
    m_nineSlices.clear();
    m_texts.clear();
    m_mapDraws.clear();
    m_mapDrawSequence.clear();
    m_lights.clear();
    m_shapes.clear();
    m_items.clear();
    m_parallaxKeys.clear();
    m_visible.clear();
    m_sequence = 0;
}

void CRenderer2D::flush(ListBuilder_t& builder, uint64_t target, uint32_t width, uint32_t height) {
    if (!builder.commands.empty()) {
        m_draw2d->submit(builder.list());
        m_draw2d->flush(target, width, height);
    }
    builder.clear();
}

void CRenderer2D::fullQuad(ListBuilder_t& builder, Draw2DTexture_t texture, EDraw2DBlend blend, const Draw2DRect_t& rect,
                           uint32_t color) {
    builder.use(texture, EDraw2DMode::kColor, blend, glm::mat3x2{1.0f});
    const float x0 = rect.x;
    const float y0 = rect.y;
    const float x1 = rect.x + rect.width;
    const float y1 = rect.y + rect.height;
    builder.quad({Draw2DVertex_t{.position = {x0, y0}, .uv = {0.0f, 0.0f}, .color = color},
                  Draw2DVertex_t{.position = {x1, y0}, .uv = {1.0f, 0.0f}, .color = color},
                  Draw2DVertex_t{.position = {x1, y1}, .uv = {1.0f, 1.0f}, .color = color},
                  Draw2DVertex_t{.position = {x0, y1}, .uv = {0.0f, 1.0f}, .color = color}});
}

// One camera: straight into its viewport of the output, or, with lights or a post stack, into its own targets first:
//   world -> A;  ambient + lights -> L;  A *= L;  post(A) -> B;  A or B -> viewport;  debug shapes on top.
void CRenderer2D::drawCamera(uint32_t index) {
    const CameraView2D_t& view = m_cameras[index].view;
    Draw2DRect_t rect;
    ViewState_t state{.camera = viewCamera(index, rect)};
    state.rect = rect;
    state.snap = state.camera.pixelSnap();
    const bool post = view.postStack.valid() && m_postFx != nullptr;
    const bool lit = view.lighting;
    const bool offscreen = post || lit;
    state.ySign = state.camera.yDown() ? 1.0f : -1.0f;
    const glm::vec2 origin = offscreen ? glm::vec2{0.0f} : glm::vec2{rect.x, rect.y};
    state.matrix = cameraMatrix(state.camera, origin);
    state.scissor = offscreen ? Draw2DRect_t{} : rect;

    const std::vector<uint32_t> items = sortedItems(index, state);
    ListBuilder_t& builder = m_builder;
    builder.clear();

    const uint32_t outputWidth = m_frame.width;
    const uint32_t outputHeight = m_frame.height;
    if (!offscreen) {
        if (view.clear) {
            fullQuad(builder, kNoDraw2DTexture, EDraw2DBlend::kOpaque, rect, packColor(view.clearColor));
        }
        buildWorld(builder, items, state);
        appendShapes(builder, state, state.matrix);
        flush(builder, m_frame.output, outputWidth, outputHeight);
        return;
    }

    const uint32_t width = static_cast<uint32_t>(std::max(1.0f, std::round(rect.width)));
    const uint32_t height = static_cast<uint32_t>(std::max(1.0f, std::round(rect.height)));
    Targets_t* targets = ensureTargets(index, width, height, lit, post);
    if (targets == nullptr) {
        return;
    }
    const Draw2DRect_t whole{.x = 0.0f, .y = 0.0f, .width = static_cast<float>(width), .height = static_cast<float>(height)};
    fullQuad(builder, kNoDraw2DTexture, EDraw2DBlend::kOpaque, whole, packColor(view.clearColor));
    buildWorld(builder, items, state);
    flush(builder, packGraphicsTexture(targets->world), width, height);

    if (lit) {
        drawLights(state, *targets, view);
        fullQuad(builder, targets->lightId, EDraw2DBlend::kMultiply, whole, 0xFFFFFFFFu);
        flush(builder, packGraphicsTexture(targets->world), width, height);
    }

    Draw2DTexture_t finished = targets->worldId;
    if (post) {
        const glm::vec2 eye = state.camera.eye();
        m_postFx->render({.stack = view.postStack,
                          .input = targets->world,
                          .output = targets->post,
                          .time = static_cast<float>(m_time),
                          .camera = {.position = {eye, 0.0f}, .orthographic = true}});
        finished = targets->postId;
    }
    fullQuad(builder, finished, EDraw2DBlend::kOpaque, rect, 0xFFFFFFFFu);
    // Debug shapes go straight into the output, in its pixels.
    ViewState_t outputState = state;
    outputState.matrix = cameraMatrix(state.camera, {rect.x, rect.y});
    outputState.scissor = rect;
    appendShapes(builder, outputState, outputState.matrix);
    flush(builder, m_frame.output, outputWidth, outputHeight);
}

// The light map: ambient everywhere, each light added as a fan whose u runs from 0 at the centre to 1 at the rim.
void CRenderer2D::drawLights(const ViewState_t& state, const Targets_t& targets, const CameraView2D_t& view) {
    ListBuilder_t& builder = m_builder;
    const Draw2DRect_t whole{.x = 0.0f, .y = 0.0f, .width = static_cast<float>(targets.width), .height = static_cast<float>(targets.height)};
    fullQuad(builder, kNoDraw2DTexture, EDraw2DBlend::kOpaque, whole, packColor(glm::vec4{view.ambient, 1.0f}));
    const math2d::Rect_t visible = state.camera.visibleRect();
    std::vector<Draw2DVertex_t> fan;
    std::vector<uint32_t> fanIndices;
    for (const Light2D_t& light : m_lights) {
        if (!math2d::overlaps(math2d::Circle_t{light.position, light.radius}, visible)) {
            continue;
        }
        const float exponentRow = std::clamp(std::round(light.falloff * 2.0f) - 1.0f, 0.0f, static_cast<float>(kFalloffRows - 1));
        const float v = (exponentRow + 0.5f) / static_cast<float>(kFalloffRows);
        const uint32_t color = packColor(glm::vec4{glm::min(light.color * light.intensity, glm::vec3{1.0f}), 1.0f});
        fan.clear();
        fanIndices.clear();
        fan.push_back({.position = light.position, .uv = {0.0f, v}, .color = color});
        for (uint32_t i = 0; i <= kLightSegments; ++i) {
            const float angle = 6.28318530718f * static_cast<float>(i) / static_cast<float>(kLightSegments);
            fan.push_back({.position = light.position + light.radius * glm::vec2{std::cos(angle), std::sin(angle)}, .uv = {1.0f, v}, .color = color});
        }
        for (uint32_t i = 1; i <= kLightSegments; ++i) {
            fanIndices.insert(fanIndices.end(), {0u, i, i + 1});
        }
        builder.use(m_falloff, EDraw2DMode::kColor, EDraw2DBlend::kAdditive, state.matrix);
        builder.mesh(fan, fanIndices);
        ++m_stats.lights;
    }
    flush(builder, packGraphicsTexture(targets.light), targets.width, targets.height);
}

void CRenderer2D::createFalloffTexture() {
    std::vector<uint8_t> pixels(static_cast<std::size_t>(kFalloffWidth) * kFalloffRows * 4);
    for (uint32_t row = 0; row < kFalloffRows; ++row) {
        const float exponent = 0.5f * static_cast<float>(row + 1);
        for (uint32_t x = 0; x < kFalloffWidth; ++x) {
            const float d = static_cast<float>(x) / static_cast<float>(kFalloffWidth - 1);
            const float value = std::pow(1.0f - d, exponent);
            uint8_t* p = &pixels[(static_cast<std::size_t>(row) * kFalloffWidth + x) * 4];
            p[0] = 255;
            p[1] = 255;
            p[2] = 255;
            p[3] = static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
    m_falloff = m_draw2d->createTexture({.width = kFalloffWidth,
                                         .height = kFalloffRows,
                                         .format = EDraw2DFormat::kRgba8,
                                         .filter = EDraw2DFilter::kLinear,
                                         .name = "render2d light falloff"},
                                        std::as_bytes(std::span(pixels)));
}

GpuTextureHandle_t CRenderer2D::makeTarget(uint32_t width, uint32_t height, const char* name, Draw2DTexture_t& wrapped) {
    const GpuTextureHandle_t texture = m_graphics->createTexture({.width = width,
                                                                  .height = height,
                                                                  .format = EGpuFormat::kRgba8Unorm,
                                                                  .usage = EGpuTextureUsage::kSampled | EGpuTextureUsage::kColorTarget,
                                                                  .debugName = name},
                                                                 {});
    if (!texture) {
        m_lastError = std::string("render2d: target: ") + m_graphics->lastError();
        return {};
    }
    wrapped = m_draw2d->wrapTexture(packGraphicsTexture(texture), width, height);
    return texture;
}

void CRenderer2D::destroyTargets(Targets_t& targets) {
    for (const Draw2DTexture_t id : {targets.worldId, targets.lightId, targets.postId}) {
        m_draw2d->destroyTexture(id);
    }
    for (const GpuTextureHandle_t texture : {targets.world, targets.light, targets.post}) {
        if (texture) {
            m_graphics->destroy(texture);
        }
    }
    targets = {};
}

CRenderer2D::Targets_t* CRenderer2D::ensureTargets(uint32_t slot, uint32_t width, uint32_t height, bool light, bool post) {
    if (m_targets.size() <= slot) {
        m_targets.resize(slot + 1);
    }
    Targets_t& targets = m_targets[slot];
    if (targets.width != width || targets.height != height) {
        destroyTargets(targets);
        targets.width = width;
        targets.height = height;
    }
    if (!targets.world) {
        targets.world = makeTarget(width, height, "render2d world", targets.worldId);
    }
    if (light && !targets.light) {
        targets.light = makeTarget(width, height, "render2d lights", targets.lightId);
    }
    if (post && !targets.post) {
        targets.post = makeTarget(width, height, "render2d post", targets.postId);
    }
    const bool ok = targets.world && (!light || targets.light) && (!post || targets.post);
    return ok ? &targets : nullptr;
}

// Renderer2D001: one renderer per process; the host hands it the modules it draws with.
ZIGZAG_EXPOSE_INTERFACE(CRenderer2D, IRenderer2D, kRenderer2DInterface)

}  // namespace zigzag

ZIGZAG_EXPORT_MODULE()
