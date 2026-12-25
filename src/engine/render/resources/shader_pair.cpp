#include "engine/render/resources/shader_pair.hpp"

#include "engine/interface/gpu_shader.hpp"

#include <utility>

namespace zigzag {

void CShaderPair::load(IShaders& shaders, std::string_view name) {
    m_name = name;
    m_vertexId = shaders.load(name, {.kind = EShaderKind::kVertex, .entry = "vertex_main"});
    m_fragmentId = shaders.load(name, {.kind = EShaderKind::kFragment, .entry = "fragment_main"});
}

bool CShaderPair::update(IGraphics& graphics, IShaders& shaders, bool& changed, std::string& error) {
    changed = false;
    const ShaderState_t vertex = shaders.state(m_vertexId);
    const ShaderState_t fragment = shaders.state(m_fragmentId);
    const bool have = m_vertex.valid() && m_fragment.valid();
    // Versions start at 1 with the first bytecode: equal non-zero versions mean "already made (or already failed)".
    if (m_vertexVersion != 0 && vertex.version == m_vertexVersion && fragment.version == m_fragmentVersion) {
        return have;
    }
    if (vertex.state != EShaderState::kReady || fragment.state != EShaderState::kReady) {
        if (vertex.state == EShaderState::kFailed || fragment.state == EShaderState::kFailed) {
            error = "render: " + m_name + ": " + (vertex.state == EShaderState::kFailed ? vertex.error : fragment.error);
        }
        return have;  // still compiling (or failed): keep what there is, never wait
    }
    std::string reason;
    const GpuShaderHandle_t newVertex = makeGpuShader(graphics, shaders, m_vertexId, EShaderStage::kVertex, m_name.c_str(), reason);
    const GpuShaderHandle_t newFragment = makeGpuShader(graphics, shaders, m_fragmentId, EShaderStage::kFragment, m_name.c_str(), reason);
    if (!newVertex.valid() || !newFragment.valid()) {
        error = "render: " + m_name + ": " + reason;
        graphics.destroy(newVertex);
        graphics.destroy(newFragment);
        m_vertexVersion = vertex.version;  // not retried every frame; the next hot reload tries again
        m_fragmentVersion = fragment.version;
        return have;
    }
    graphics.destroy(std::exchange(m_vertex, newVertex));
    graphics.destroy(std::exchange(m_fragment, newFragment));
    m_vertexVersion = vertex.version;
    m_fragmentVersion = fragment.version;
    changed = true;
    return true;
}

void CShaderPair::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_vertex, {}));
    graphics.destroy(std::exchange(m_fragment, {}));
    m_vertexVersion = m_fragmentVersion = 0;
}

}  // namespace zigzag
