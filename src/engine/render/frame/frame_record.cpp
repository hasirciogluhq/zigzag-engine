// The GPU side of the 3D frame: CRenderSystem::endFrame and the passes it records.
#include "engine/render/frame/render_system.hpp"

#include "engine/interface/i_post_fx.hpp"
#include "engine/interface/i_profiler.hpp"

#include <algorithm>
#include <array>
#include <utility>

#include <glm/matrix.hpp>

namespace zigzag {
namespace {

[[nodiscard]] MaterialViewBlock_t viewBlock(const glm::mat4& viewProjection, const glm::vec3& eye, float time, const Fog_t* fog,
                                            uint32_t width, uint32_t height) {
    const glm::vec2 size{static_cast<float>(std::max(width, 1u)), static_cast<float>(std::max(height, 1u))};
    MaterialViewBlock_t block{.viewProjection = viewProjection,
                              .invViewProjection = glm::inverse(viewProjection),
                              .cameraPosition = glm::vec4{eye, time},
                              .viewport = glm::vec4{size, 1.0f / size.x, 1.0f / size.y}};
    if (fog != nullptr) {
        block.fog = glm::vec4{fog->color, fog->density};
    }
    return block;
}

}  // namespace

void CRenderSystem::recordShadows(View_t& view) {
    const LightingFrame_t& lighting = view.lighting;
    if (lighting.shadowViews.empty() || !lighting.shadowAtlas.valid()) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("render shadow pass");
    IGraphics& graphics = *m_graphics;
    graphics.beginRenderPass({.depth = {.texture = lighting.shadowAtlas, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore},
                              .debugName = "render-shadows"});
    ++m_stats.passes;
    const RecordContext_t context{.graphics = m_graphics,
                                  .items = m_items,
                                  .bones = m_bones,
                                  .instanceBuffer = m_instanceBuffer.buffer(),
                                  .stats = &m_stats,
                                  .draws = &m_stats.shadowDrawCalls};
    for (size_t s = 0; s < lighting.shadowViews.size(); ++s) {
        const ShadowView_t& shadow = lighting.shadowViews[s];
        if (shadow.rect.width == 0 || shadow.rect.height == 0) {
            continue;
        }
        graphics.setViewport({.x = static_cast<float>(shadow.rect.x),
                              .y = static_cast<float>(shadow.rect.y),
                              .width = static_cast<float>(shadow.rect.width),
                              .height = static_cast<float>(shadow.rect.height)});
        graphics.setScissor({.x = static_cast<int32_t>(shadow.rect.x),
                             .y = static_cast<int32_t>(shadow.rect.y),
                             .width = shadow.rect.width,
                             .height = shadow.rect.height});
        const MaterialViewBlock_t block = viewBlock(shadow.viewProjection, shadow.eye, m_frame.timeSeconds, nullptr, shadow.rect.width,
                                                    shadow.rect.height);
        graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
        graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);
        recordBatches(context, view.shadows[s]);
        ++m_stats.shadowViews;
    }
    graphics.endRenderPass();
}

// Normal, roughness and reflectance of what the colour pass will show without its transparent draws. Before the colour pass,
// which clears the depth again, so the view needs no second depth image.
GpuTextureHandle_t CRenderSystem::recordSurface(View_t& view, const MaterialViewBlock_t& block, GpuTextureHandle_t depth) {
    if (!view.wantsSurface) {
        return {};
    }
    ZIGZAG_PROFILE_SCOPE("render surface pass");
    IGraphics& graphics = *m_graphics;
    const GpuTextureHandle_t surface = m_targets.acquire(graphics, ETargetUse::kSurface, view.hdrWidth, view.hdrHeight, kSurfaceFormat);
    if (!surface.valid()) {
        fail(std::string{"could not create the view's surface image: "} + graphics.lastError());
        return {};
    }
    constexpr glm::vec4 kNothing{0.0f, 0.0f, 1.0f, -1.0f};  // as in postfx_surface.hlsli: no surface drawn here
    GpuRenderPassDesc_t pass{.colorCount = 1,
                             .depth = {.texture = depth, .load = EGpuLoadOp::kClear,
                                       .store = view.wantsLight ? EGpuStoreOp::kStore : EGpuStoreOp::kDontCare},
                             .debugName = "render-surface"};
    pass.colors[0] = {.texture = surface, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore, .clearColor = kNothing};
    graphics.beginRenderPass(pass);
    ++m_stats.passes;
    graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
    graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);
    recordBatches({.graphics = m_graphics,
                   .items = m_items,
                   .bones = m_bones,
                   .instanceBuffer = m_instanceBuffer.buffer(),
                   .stats = &m_stats,
                   .draws = &m_stats.surfaceDrawCalls},
                  view.surface);
    graphics.endRenderPass();
    return surface;
}

// After the colour pass: what the camera did to every pixel of the depth image, then the draws that moved themselves over it. Their
// shader compares the depth, so the pass has no depth target and draws only what moved.
GpuTextureHandle_t CRenderSystem::recordMotion(View_t& view, const MaterialViewBlock_t& block, GpuTextureHandle_t depth) {
    if (!view.wantsMotion || !m_cameraMotion.ready(*m_graphics, *m_shaders, m_lastError)) {
        return {};
    }
    ZIGZAG_PROFILE_SCOPE("render motion pass");
    IGraphics& graphics = *m_graphics;
    const GpuTextureHandle_t motion = m_targets.acquire(graphics, ETargetUse::kMotion, view.hdrWidth, view.hdrHeight, kMotionFormat);
    if (!motion.valid()) {
        fail(std::string{"could not create the view's motion image: "} + graphics.lastError());
        return {};
    }
    GpuRenderPassDesc_t pass{.colorCount = 1, .debugName = "render-motion"};
    pass.colors[0] = {.texture = motion, .load = EGpuLoadOp::kDontCare, .store = EGpuStoreOp::kStore};
    graphics.beginRenderPass(pass);
    ++m_stats.passes;
    m_cameraMotion.draw(graphics, depth, view.now, view.last);
    ++m_stats.drawCalls;
    ++m_stats.motionDrawCalls;

    const glm::mat4 steady = view.now.steadyProjection * view.now.view;
    MaterialMotionBlock_t previous{.steadyViewProjection = steady,
                                   .steadyInvViewProjection = glm::inverse(steady),
                                   .previousView = viewBlock(view.last.steadyProjection * view.last.view,
                                                             glm::vec3{glm::inverse(view.last.view)[3]}, view.last.time, nullptr,
                                                             view.hdrWidth, view.hdrHeight)};
    previous.previousView.fog = block.fog;
    graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
    graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);
    graphics.setUniformBytes(EShaderStage::kVertex, kMaterialMotionSlot, std::as_bytes(std::span{&previous, 1}).first(kMaterialMotionBytes));
    const std::array depthBinding{LightingBinding_t{.kind = ELightingBinding::kTexture, .texture = depth, .sampler = m_cameraMotion.sampler()}};
    recordBatches({.graphics = m_graphics,
                   .items = m_items,
                   .bones = m_bones,
                   .instanceBuffer = m_instanceBuffer.buffer(),
                   .lighting = depthBinding,  // nothing of lighting's: the one texture of fragment_motion
                   .stats = &m_stats,
                   .draws = &m_stats.motionDrawCalls,
                   .previous = m_previous,
                   .motion = &previous},
                  view.motion);
    graphics.endRenderPass();
    return motion;
}

// A copy of the picture so far, between the opaque draws and the rest.
GpuTextureHandle_t CRenderSystem::recordOpaque(const View_t& view, GpuTextureHandle_t hdr) {
    IGraphics& graphics = *m_graphics;
    const GpuTextureHandle_t opaque = m_targets.acquire(graphics, ETargetUse::kOpaque, view.hdrWidth, view.hdrHeight, kHdrFormat);
    if (!opaque.valid()) {
        fail(std::string{"could not create the view's opaque image: "} + graphics.lastError());
        return {};
    }
    graphics.copyTexture({.texture = hdr}, {.texture = opaque});
    return opaque;
}

void CRenderSystem::recordView(View_t& view, size_t index) {
    ZIGZAG_PROFILE_SCOPE("render view");
    IGraphics& graphics = *m_graphics;
    if (m_lighting != nullptr) {
        if (index != m_lastPreparedView) {
            m_lighting->prepare(lightingView(view), view.lighting);
            m_lastPreparedView = index;
        }
        recordShadows(view);
        m_lighting->upload();
    }

    const GpuTextureHandle_t hdr = m_targets.acquire(graphics, ETargetUse::kHdr, view.hdrWidth, view.hdrHeight, kHdrFormat);
    const GpuTextureHandle_t depth = m_targets.acquire(graphics, ETargetUse::kDepth, view.hdrWidth, view.hdrHeight, m_depthFormat);
    if (!hdr.valid() || !depth.valid()) {
        fail(std::string{"could not create the view's targets: "} + graphics.lastError());
        return;
    }
    const MaterialViewBlock_t block = viewBlock(view.projection * view.desc.view, view.eye, m_frame.timeSeconds,
                                                m_lighting != nullptr ? &view.lighting.fog : nullptr, view.hdrWidth, view.hdrHeight);
    SceneImages_t images{.hdr = hdr, .depth = depth, .surface = recordSurface(view, block, depth)};
    if (m_lighting != nullptr) {
        recordLight(view, images);
    }

    GpuRenderPassDesc_t pass{.colorCount = 1,
                             .depth = {.texture = depth, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore},
                             .debugName = "render-color"};
    pass.colors[0] = {.texture = hdr, .load = EGpuLoadOp::kClear, .store = EGpuStoreOp::kStore, .clearColor = view.desc.clearColor};
    graphics.beginRenderPass(pass);
    ++m_stats.passes;
    graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
    graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);

    RecordContext_t context{.graphics = m_graphics,
                            .items = m_items,
                            .bones = m_bones,
                            .instanceBuffer = m_instanceBuffer.buffer(),
                            .lighting = m_lighting != nullptr ? m_lighting->bindings() : std::span<const LightingBinding_t>{},
                            .stats = &m_stats};
    // Queues in order; world-space text and debug lines after the transparent queue, the overlay queue last.
    const auto startOf = [&view](EMaterialQueue queue) {
        return std::ranges::partition_point(view.color, [queue](const Batch_t& batch) { return batch.queue < queue; });
    };
    const auto overlay = startOf(EMaterialQueue::kOverlay);
    auto next = view.color.begin();
    const auto transparent = startOf(EMaterialQueue::kTransparent);
    const bool readsDepth = std::ranges::any_of(view.color, [](const Batch_t& batch) { return batch.material->sceneDepth; });
    const bool keepsOpaque = view.wantsOpaque && (transparent != view.color.end() || m_worldText.glyphCount() > 0 || m_lines.lineCount() > 0);
    if (readsDepth || keepsOpaque) {
        // The opaque scene first, its depth or its picture into a texture, then the rest in a second pass over the same targets.
        next = transparent;
        recordBatches(context, std::span{view.color.begin(), next});
        graphics.endRenderPass();
        if (keepsOpaque) {
            images.opaque = recordOpaque(view, hdr);
        }
        if (readsDepth) {
            context.sceneDepth = m_sceneDepth.record(graphics, *m_shaders, m_targets, depth, view.hdrWidth, view.hdrHeight,
                                                     view.projection, m_stats, m_lastError);
            context.sceneDepthSampler = m_sceneDepth.sampler();
        }
        pass.colors[0].load = EGpuLoadOp::kLoad;
        pass.depth.load = EGpuLoadOp::kLoad;
        pass.debugName = "render-transparent";
        graphics.beginRenderPass(pass);
        ++m_stats.passes;
        graphics.setUniforms(EShaderStage::kVertex, kMaterialViewSlot, block);
        graphics.setUniforms(EShaderStage::kFragment, kMaterialViewSlot, block);  // the depth pass used this slot
    }
    recordBatches(context, std::span{next, overlay});
    m_worldText.draw(graphics, view.viewInverse, view.desc.layerMask, m_stats);
    m_lines.draw(graphics, m_stats);
    recordBatches(context, std::span{overlay, view.color.end()});
    graphics.endRenderPass();

    images.motion = recordMotion(view, block, depth);
    resolveOutput(view, images);
    if (view.desc.historyId != 0) {
        m_histories.store(view.now);
    }
}

PostRenderDesc_t CRenderSystem::postDesc(const View_t& view, const SceneImages_t& images) const {
    return {.stack = view.desc.postStack,
            .input = images.hdr,
            .depth = images.depth,
            .time = m_frame.timeSeconds,
            .camera = {.position = view.eye, .nearPlane = view.nearPlane, .farPlane = view.farPlane, .orthographic = view.orthographic},
            .sun = view.lighting.sun,  // recordView drew this view's shadows into the atlas last
            .view = view.desc.view,
            .projection = view.projection,
            .surface = images.surface,
            .motion = images.motion,
            .previousView = view.last.view,
            .previousProjection = view.last.projection,
            .jitter = view.now.jitter,
            .previousJitter = view.last.jitter,
            .deltaSeconds = view.deltaSeconds,
            .historyId = view.desc.historyId,
            .historyValid = view.historyValid,
            .opaque = images.opaque,
            .historyFrames = view.now.frames};
}

// Between the surface pass and the colour pass: how much light reaches each pixel, for the lit shaders of the colour pass.
void CRenderSystem::recordLight(const View_t& view, const SceneImages_t& images) {
    GpuTextureHandle_t occlusion;
    if (view.wantsLight && images.surface.valid()) {
        ZIGZAG_PROFILE_SCOPE("render light effects");
        occlusion = m_postfx->renderLight(postDesc(view, images));
    }
    m_lighting->setScreenOcclusion(occlusion);
}

// postfx finishes the HDR image into the view's rectangle (through a pooled image when the view covers only part of
// its target); without postfx the HDR image is blitted there as it is.
void CRenderSystem::resolveOutput(View_t& view, const SceneImages_t& images) {
    ZIGZAG_PROFILE_SCOPE("render post effects");
    IGraphics& graphics = *m_graphics;
    if (m_postfx == nullptr) {
        graphics.blitTexture({.texture = images.hdr}, view.rect, EGpuFilter::kLinear);
        return;
    }
    PostRenderDesc_t post = postDesc(view, images);
    if (view.wholeTarget) {
        post.output = view.swapchain ? GpuTextureHandle_t{} : view.target;
        post.encodeSrgb = !view.swapchain && view.desc.encodeSrgb;
        m_postfx->render(post);
        return;
    }
    const GpuTextureHandle_t output = m_targets.acquire(graphics, ETargetUse::kOutput, view.rect.width, view.rect.height, view.targetFormat);
    if (!output.valid()) {
        fail(std::string{"could not create the view's output image: "} + graphics.lastError());
        return;
    }
    post.output = output;
    // The intermediate has the target's format: encode like the swapchain would, or as the view asks.
    post.encodeSrgb = view.swapchain ? !isSrgbFormat(view.targetFormat) : view.desc.encodeSrgb;
    m_postfx->render(post);
    graphics.blitTexture({.texture = output}, view.rect, EGpuFilter::kNearest);
}

void CRenderSystem::endFrame() {
    if (!m_initialized) {
        return;
    }
    ZIGZAG_PROFILE_SCOPE("render frame");
    m_stats = {};
    m_stats.submitted = static_cast<uint32_t>(m_items.size());
    m_stats.meshes = m_meshes.count();
    m_stats.debugLines = m_lines.lineCount();
    m_stats.textGlyphs = m_worldText.glyphCount();

    // A frame the host began is drawn into and left open (others draw on top, the host presents).
    const bool wantsSwapchain = std::ranges::any_of(m_viewDescs, [](const ViewDesc_t& view) { return !view.target.valid(); });
    const std::optional<GpuFrame_t> hostFrame = m_graphics->currentFrame();
    std::optional<GpuFrame_t> frame = hostFrame;
    bool began = false;
    if (!frame && wantsSwapchain) {
        frame = m_graphics->beginFrame();
        began = frame.has_value();
    }

    // The same time again is a new frame when a view is drawn again: the game is paused, but the camera may move.
    const bool newTime = m_histories.advance(m_frame.timeSeconds, m_frame.deltaSeconds);
    if (newTime || std::ranges::any_of(m_viewDescs, [this](const ViewDesc_t& view) { return m_histories.drawnThisFrame(view.historyId); })) {
        m_drawHistory.beginFrame();
    }
    resolveViews(frame);
    if (!m_views.empty()) {
        storeDraws();
        prepareLighting();
        cullViews();
        selectViewItems();
        prepareMaterials(EPassKind::kColor);
        if (std::ranges::any_of(m_views, &View_t::wantsSurface)) {
            ensureSurfacePasses();
            prepareMaterials(EPassKind::kSurface);
        }
        if (std::ranges::any_of(m_views, &View_t::wantsMotion)) {
            ensureMotionPasses();
            prepareMaterials(EPassKind::kMotion);
        }
        const auto withShadows = std::ranges::find_if(m_views, [](const View_t& view) { return !view.lighting.shadowViews.empty(); });
        if (withShadows != m_views.end()) {
            const ShadowView_t& first = withShadows->lighting.shadowViews.front();
            ensureShadowPasses(withShadows->lighting.shadowAtlasFormat, first.depthBiasConstant, first.depthBiasSlope);
            prepareMaterials(EPassKind::kShadow);
        }
        buildViewBatches();

        // One upload for the whole frame, before any render pass.
        if (!m_instanceBuffer.upload(*m_graphics, std::as_bytes(std::span{m_instances}), "render-instances")) {
            m_lastError = std::string{"could not create the instance buffer: "} + m_graphics->lastError();
        }
        m_lines.upload(*m_graphics, *m_shaders, m_lastError);
        m_worldText.upload(*m_graphics, *m_shaders, m_text, m_lastError);

        for (size_t index = 0; index < m_views.size(); ++index) {
            recordView(m_views[index], index);
        }
    }
    m_stats.views = static_cast<uint32_t>(m_views.size());
    ZIGZAG_PROFILE_COUNTER("render draw calls", m_stats.drawCalls);
    ZIGZAG_PROFILE_COUNTER("render triangles", m_stats.triangles);

    if (began) {
        m_graphics->endFrame();
    } else if (!hostFrame && !m_views.empty()) {
        m_graphics->submit();  // off-screen views only
    }
    m_targets.endFrame(*m_graphics);

    m_viewDescs.clear();
    m_items.clear();
    m_bones.clear();
    m_lodMeshes.clear();
    m_lines.clear();
    m_worldText.clear();
}

}  // namespace zigzag
