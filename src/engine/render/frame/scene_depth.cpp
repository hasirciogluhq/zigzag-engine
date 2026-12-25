#include "engine/render/frame/scene_depth.hpp"

#include <utility>

#include <glm/vec4.hpp>

namespace zigzag {
namespace {

constexpr EGpuFormat kFormat = EGpuFormat::kR32Float;

}  // namespace

void CSceneDepth::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_pipeline, {}));
    graphics.destroy(std::exchange(m_sampler, {}));
    m_shaders.destroy(graphics);
    m_loaded = false;
}

bool CSceneDepth::ensurePipeline(IGraphics& graphics, IShaders& shaders, std::string& error) {
    if (!m_loaded) {
        m_shaders.load(shaders, "render_scene_depth");
        m_sampler = graphics.createSampler({.minFilter = EGpuFilter::kNearest,
                                            .magFilter = EGpuFilter::kNearest,
                                            .mipFilter = EGpuFilter::kNearest,
                                            .debugName = "render-scene-depth"});
        m_loaded = true;
    }
    bool changed = false;
    if (!m_shaders.update(graphics, shaders, changed, error)) {
        return false;
    }
    if (changed || !m_pipeline.valid()) {
        graphics.destroy(std::exchange(m_pipeline, {}));
        GpuPipelineDesc_t desc{.vertexShader = m_shaders.vertex(),
                               .fragmentShader = m_shaders.fragment(),
                               .depth = {.test = false, .write = false},
                               .colorTargetCount = 1,
                               .debugName = "render-scene-depth"};
        desc.colorTargets[0] = {.format = kFormat};
        m_pipeline = graphics.createPipeline(desc);
        if (!m_pipeline.valid()) {
            error = std::string{"render: scene depth pipeline: "} + graphics.lastError();
        }
    }
    return m_pipeline.valid();
}

GpuTextureHandle_t CSceneDepth::record(IGraphics& graphics, IShaders& shaders, CTargetPool& targets, GpuTextureHandle_t depth,
                                       uint32_t width, uint32_t height, const glm::mat4& projection, RenderStats_t& stats,
                                       std::string& error) {
    if (!ensurePipeline(graphics, shaders, error)) {
        return {};
    }
    const GpuTextureHandle_t target = targets.acquire(graphics, ETargetUse::kSceneDepth, width, height, kFormat);
    if (!target.valid()) {
        error = std::string{"render: scene depth target: "} + graphics.lastError();
        return {};
    }
    GpuRenderPassDesc_t pass{.colorCount = 1, .debugName = "render-scene-depth"};
    pass.colors[0] = {.texture = target, .load = EGpuLoadOp::kDontCare, .store = EGpuStoreOp::kStore};
    graphics.beginRenderPass(pass);
    graphics.bindPipeline(m_pipeline);
    graphics.bindTexture(EShaderStage::kFragment, 0, depth, m_sampler);
    graphics.setUniforms(EShaderStage::kFragment, 0,
                         glm::vec4{projection[2][2], projection[3][2], projection[2][3], projection[3][3]});
    graphics.draw(3, 1, 0);
    graphics.endRenderPass();
    ++stats.passes;
    ++stats.drawCalls;
    return target;
}

}  // namespace zigzag
