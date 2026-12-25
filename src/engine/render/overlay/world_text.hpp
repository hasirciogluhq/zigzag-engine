#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/i_text.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/render/draw/vertex_layouts.hpp"
#include "engine/render/resources/dynamic_buffer.hpp"
#include "engine/render/resources/shader_pair.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include <glm/mat4x4.hpp>

namespace zigzag {

// World-space text (render_text.hlsl): laid out through IText at submit, glyph quads as triangles grouped by atlas
// page, atlas pages as R8 textures updated from IText::changedRows() since the version each holds.
class CWorldText {
public:
    void load(IGraphics& graphics, IShaders& shaders, EGpuFormat depthFormat);
    void destroy(IGraphics& graphics);
    void clear();
    void add(IText& text, const WorldText_t& desc);
    [[nodiscard]] uint32_t glyphCount() const { return m_glyphs; }
    // Outside a render pass: shaders / pipeline, atlas pages, vertices.
    void upload(IGraphics& graphics, IShaders& shaders, IText* text, std::string& error);
    // Inside the colour pass (view block pushed). viewInverse: the camera's world matrix (billboard axes).
    void draw(IGraphics& graphics, const glm::mat4& viewInverse, uint32_t layerMask, RenderStats_t& stats) const;

private:
    // The glyphs of one submitText() that use one page, in submit order until upload() groups them.
    struct Run_t {
        uint32_t page = 0;
        uint8_t layer = 0;
        uint32_t first = 0;  // vertices
        uint32_t count = 0;
    };
    struct Page_t {
        GpuTextureHandle_t texture;
        uint32_t version = 0;
        bool sdf = false;
    };

    void updatePages(IGraphics& graphics, IText& text);

    CShaderPair m_shaders;
    GpuPipelineHandle_t m_pipeline;
    GpuSamplerHandle_t m_sampler;
    EGpuFormat m_depthFormat = EGpuFormat::kD32Float;
    CDynamicBuffer m_buffer;
    std::vector<TextVertex_t> m_vertices;   // submit order
    std::vector<Run_t> m_runs;
    std::vector<Run_t> m_drawRuns;          // after upload(): by page and layer, into the uploaded vertices
    std::vector<Page_t> m_pages;
    uint32_t m_atlasGeneration = 0;
    uint32_t m_glyphs = 0;
    bool m_uploaded = false;
};

}  // namespace zigzag
