#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace zigzag {

// A vertex + fragment shader of the renderer's own (assets/shaders/render_*.hlsl) turned into GPU shaders once
// IShaders has the bytecode, and again after a hot reload. Never waits.
class CShaderPair {
public:
    void load(IShaders& shaders, std::string_view name);
    // true when GPU shaders exist; `changed` is set when they were (re)made in this call (pipelines must follow).
    bool update(IGraphics& graphics, IShaders& shaders, bool& changed, std::string& error);
    void destroy(IGraphics& graphics);
    [[nodiscard]] GpuShaderHandle_t vertex() const { return m_vertex; }
    [[nodiscard]] GpuShaderHandle_t fragment() const { return m_fragment; }

private:
    std::string m_name;
    ShaderId_t m_vertexId = 0;
    ShaderId_t m_fragmentId = 0;
    uint32_t m_vertexVersion = 0;
    uint32_t m_fragmentVersion = 0;
    GpuShaderHandle_t m_vertex;
    GpuShaderHandle_t m_fragment;
};

}  // namespace zigzag
