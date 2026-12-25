#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/render/draw/vertex_layouts.hpp"
#include "engine/render/resources/dynamic_buffer.hpp"
#include "engine/render/resources/shader_pair.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace zigzag {

// Debug lines (render_debug.hlsl): collected during the frame, uploaded once, drawn in every view's colour pass.
class CDebugLines {
public:
    void load(IShaders& shaders, EGpuFormat depthFormat);
    void destroy(IGraphics& graphics);
    void clear() { m_vertices.clear(); }
    void add(const glm::vec3& from, const glm::vec3& to, const glm::vec4& color);
    [[nodiscard]] uint32_t lineCount() const { return static_cast<uint32_t>(m_vertices.size() / 2); }
    // Outside a render pass: makes the pipeline once the shaders are ready, uploads the vertices.
    void upload(IGraphics& graphics, IShaders& shaders, std::string& error);
    // Inside the colour pass (view block pushed).
    void draw(IGraphics& graphics, RenderStats_t& stats) const;

private:
    CShaderPair m_shaders;
    GpuPipelineHandle_t m_pipeline;
    EGpuFormat m_depthFormat = EGpuFormat::kD32Float;
    CDynamicBuffer m_buffer;
    std::vector<LineVertex_t> m_vertices;
    bool m_uploaded = false;
};

}  // namespace zigzag
