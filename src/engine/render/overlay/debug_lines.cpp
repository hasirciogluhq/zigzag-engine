#include "engine/render/overlay/debug_lines.hpp"

#include "engine/render/resources/target_pool.hpp"

#include <span>
#include <utility>

namespace zigzag {

void CDebugLines::load(IShaders& shaders, EGpuFormat depthFormat) {
    m_depthFormat = depthFormat;
    m_shaders.load(shaders, "render_debug");
}

void CDebugLines::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_pipeline, {}));
    m_shaders.destroy(graphics);
    m_buffer.destroy(graphics);
    m_vertices.clear();
    m_uploaded = false;
}

void CDebugLines::add(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color) {
    if (m_vertices.size() < static_cast<size_t>(kMaxDebugLines) * 2) {
        m_vertices.push_back({.position = from, .color = color});
        m_vertices.push_back({.position = to, .color = color});
    }
}

void CDebugLines::upload(IGraphics& graphics, IShaders& shaders, std::string& error) {
    m_uploaded = false;
    if (m_vertices.empty()) {
        return;
    }
    bool changed = false;
    if (!m_shaders.update(graphics, shaders, changed, error)) {
        return;  // still compiling: no lines this frame
    }
    if (changed || !m_pipeline.valid()) {
        graphics.destroy(std::exchange(m_pipeline, {}));
        GpuPipelineDesc_t desc{.vertexShader = m_shaders.vertex(),
                               .fragmentShader = m_shaders.fragment(),
                               .vertexLayout = lineVertexLayout(),
                               .topology = EGpuTopology::kLineList,
                               .depth = {.test = true, .write = false, .compare = EGpuCompare::kLessEqual},
                               .colorTargetCount = 1,
                               .depthFormat = m_depthFormat,
                               .debugName = "render-debug-lines"};
        desc.colorTargets[0] = {.format = kHdrFormat};
        m_pipeline = graphics.createPipeline(desc);
        if (!m_pipeline.valid()) {
            error = std::string{"render: debug line pipeline: "} + graphics.lastError();
            return;
        }
    }
    m_uploaded = m_buffer.upload(graphics, std::as_bytes(std::span{m_vertices}), "render-debug-lines");
}

void CDebugLines::draw(IGraphics& graphics, RenderStats_t& stats) const {
    if (!m_uploaded || !m_pipeline.valid()) {
        return;
    }
    graphics.bindPipeline(m_pipeline);
    graphics.bindVertexBuffer(0, m_buffer.buffer(), 0);
    graphics.draw(static_cast<uint32_t>(m_vertices.size()), 1, 0);
    ++stats.drawCalls;
}

}  // namespace zigzag
