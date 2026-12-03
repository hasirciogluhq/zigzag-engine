#include "engine/render/lines_text.hpp"

#include <algorithm>
#include <numeric>
#include <span>
#include <utility>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

namespace zigzag {
namespace {

struct TextAxes_t {  // render_text.hlsl vertex b1
    glm::vec4 right{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec4 up{0.0f, 1.0f, 0.0f, 0.0f};
};

struct TextPage_t {  // render_text.hlsl fragment b1
    glm::vec4 page{0.0f};
};

constexpr uint32_t kTextAxesSlot = 1;
constexpr uint32_t kTextPageSlot = 1;

}  // namespace

// ---------------------------------------------------------------------------
// debug lines
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// world-space text
// ---------------------------------------------------------------------------

void CWorldText::load(IGraphics& graphics, IShaders& shaders, EGpuFormat depthFormat) {
    m_depthFormat = depthFormat;
    m_shaders.load(shaders, "render_text");
    m_sampler = graphics.createSampler({.mipFilter = EGpuFilter::kNearest, .debugName = "render-text"});
}

void CWorldText::destroy(IGraphics& graphics) {
    graphics.destroy(std::exchange(m_pipeline, {}));
    graphics.destroy(std::exchange(m_sampler, {}));
    for (const Page_t& page : m_pages) {
        graphics.destroy(page.texture);
    }
    m_pages.clear();
    m_shaders.destroy(graphics);
    m_buffer.destroy(graphics);
    clear();
}

void CWorldText::clear() {
    m_vertices.clear();
    m_runs.clear();
    m_drawRuns.clear();
    m_glyphs = 0;
    m_uploaded = false;
}

void CWorldText::add(IText& text, const WorldText_t& desc) {
    if (desc.utf8.empty() || desc.pixelSize <= 0.0f || desc.height <= 0.0f || desc.layer >= kMaxRenderLayers) {
        return;
    }
    const float scale = desc.height / desc.pixelSize;  // world units per layout pixel
    LayoutOptions_t options{.maxWidth = desc.maxWidth > 0.0f ? desc.maxWidth / scale : 0.0f, .align = desc.align};
    options.shape.size = desc.pixelSize;
    const TextLayout_t layout = text.layout(desc.family, desc.utf8, options);

    const glm::vec2 pivot{desc.pivot.x * layout.width, desc.pivot.y * layout.height};
    const glm::vec3 origin{desc.transform[3]};
    const float billboardScale = glm::length(glm::vec3{desc.transform[0]});
    const auto vertex = [&](float px, float py, float u, float v) {
        const glm::vec2 local{(px - pivot.x) * scale, -(py - pivot.y) * scale};
        if (desc.billboard) {
            return TextVertex_t{.anchor = glm::vec4{origin, 1.0f}, .offsetUv = glm::vec4{local * billboardScale, u, v}, .color = desc.color};
        }
        const glm::vec3 world{desc.transform * glm::vec4{local, 0.0f, 1.0f}};
        return TextVertex_t{.anchor = glm::vec4{world, 0.0f}, .offsetUv = glm::vec4{0.0f, 0.0f, u, v}, .color = desc.color};
    };

    const size_t firstRun = m_runs.size();
    for (const GlyphQuad_t& quad : layout.quads) {
        const float x0 = quad.rect.x;
        const float y0 = quad.rect.y;
        const float x1 = x0 + quad.rect.width;
        const float y1 = y0 + quad.rect.height;
        const float u0 = quad.uv.x;
        const float v0 = quad.uv.y;
        const float u1 = u0 + quad.uv.width;
        const float v1 = v0 + quad.uv.height;
        const auto first = static_cast<uint32_t>(m_vertices.size());
        m_vertices.push_back(vertex(x0, y0, u0, v0));
        m_vertices.push_back(vertex(x0, y1, u0, v1));
        m_vertices.push_back(vertex(x1, y1, u1, v1));
        m_vertices.push_back(vertex(x0, y0, u0, v0));
        m_vertices.push_back(vertex(x1, y1, u1, v1));
        m_vertices.push_back(vertex(x1, y0, u1, v0));
        if (m_runs.size() > firstRun && m_runs.back().page == quad.page) {
            m_runs.back().count += 6;
        } else {
            m_runs.push_back({.page = quad.page, .layer = desc.layer, .first = first, .count = 6});
        }
        ++m_glyphs;
    }
}

void CWorldText::updatePages(IGraphics& graphics, IText& text) {
    const uint32_t generation = text.stats().atlasGeneration;
    if (generation != m_atlasGeneration) {  // clearAtlas(): every old page is gone
        for (const Page_t& page : m_pages) {
            graphics.destroy(page.texture);
        }
        m_pages.clear();
        m_atlasGeneration = generation;
    }
    const std::vector<TextAtlasPage_t> pages = text.atlasPages();
    for (size_t i = 0; i < pages.size(); ++i) {
        const TextAtlasPage_t& page = pages[i];
        if (i >= m_pages.size()) {
            const GpuTextureHandle_t texture = graphics.createTexture(
                {.width = page.width, .height = page.height, .format = EGpuFormat::kR8Unorm, .debugName = "render-text-page"}, page.pixels);
            m_pages.push_back({.texture = texture, .version = page.version, .sdf = page.raster == EGlyphRaster::kSdf});
            continue;
        }
        Page_t& known = m_pages[i];
        if (known.version == page.version) {
            continue;
        }
        // Only the rows that changed since the version this texture holds (other drawers share the atlas).
        const TextAtlasRows_t rows = text.changedRows(static_cast<uint32_t>(i), known.version);
        if (rows.height > 0) {
            graphics.uploadTexture({.texture = known.texture, .y = rows.y, .width = page.width, .height = rows.height},
                                   rowPixels(page, rows));
        }
        known.version = page.version;
    }
}

void CWorldText::upload(IGraphics& graphics, IShaders& shaders, IText* text, std::string& error) {
    m_uploaded = false;
    m_drawRuns.clear();
    if (text == nullptr || m_vertices.empty()) {
        return;
    }
    bool changed = false;
    if (!m_shaders.update(graphics, shaders, changed, error)) {
        return;  // still compiling: no text this frame
    }
    if (changed || !m_pipeline.valid()) {
        graphics.destroy(std::exchange(m_pipeline, {}));
        GpuPipelineDesc_t desc{.vertexShader = m_shaders.vertex(),
                               .fragmentShader = m_shaders.fragment(),
                               .vertexLayout = textVertexLayout(),
                               .depth = {.test = true, .write = false, .compare = EGpuCompare::kLessEqual},
                               .colorTargetCount = 1,
                               .depthFormat = m_depthFormat,
                               .debugName = "render-text"};
        desc.colorTargets[0] = {.format = kHdrFormat, .blend = EGpuBlend::kAlpha};
        m_pipeline = graphics.createPipeline(desc);
        if (!m_pipeline.valid()) {
            error = std::string{"render: text pipeline: "} + graphics.lastError();
            return;
        }
    }
    updatePages(graphics, *text);

    // Group the runs by page, then layer, so one draw covers a page wherever the layers allow.
    std::vector<uint32_t> order(m_runs.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [this](uint32_t a, uint32_t b) {
        return std::pair{m_runs[a].page, m_runs[a].layer} < std::pair{m_runs[b].page, m_runs[b].layer};
    });
    std::vector<TextVertex_t> grouped;
    grouped.reserve(m_vertices.size());
    for (const uint32_t index : order) {
        const Run_t& run = m_runs[index];
        const auto first = static_cast<uint32_t>(grouped.size());
        grouped.insert(grouped.end(), m_vertices.begin() + run.first, m_vertices.begin() + run.first + run.count);
        if (!m_drawRuns.empty() && m_drawRuns.back().page == run.page && m_drawRuns.back().layer == run.layer) {
            m_drawRuns.back().count += run.count;
        } else {
            m_drawRuns.push_back({.page = run.page, .layer = run.layer, .first = first, .count = run.count});
        }
    }
    m_uploaded = m_buffer.upload(graphics, std::as_bytes(std::span{grouped}), "render-text");
}

void CWorldText::draw(IGraphics& graphics, const glm::mat4& viewInverse, uint32_t layerMask, RenderStats_t& stats) const {
    if (!m_uploaded || !m_pipeline.valid()) {
        return;
    }
    graphics.bindPipeline(m_pipeline);
    graphics.setUniforms(EShaderStage::kVertex, kTextAxesSlot,
                         TextAxes_t{.right = glm::vec4{glm::vec3{viewInverse[0]}, 0.0f}, .up = glm::vec4{glm::vec3{viewInverse[1]}, 0.0f}});
    graphics.bindVertexBuffer(0, m_buffer.buffer(), 0);
    for (size_t i = 0; i < m_drawRuns.size();) {
        const Run_t& run = m_drawRuns[i];
        uint32_t count = 0;
        size_t end = i;
        // Runs of one page are contiguous; draw the ones whose layer the view shows, merged while adjacent.
        while (end < m_drawRuns.size() && m_drawRuns[end].page == run.page && ((layerMask >> m_drawRuns[end].layer) & 1u) != 0) {
            count += m_drawRuns[end].count;
            ++end;
        }
        if (count > 0 && run.page < m_pages.size() && m_pages[run.page].texture.valid()) {
            const Page_t& page = m_pages[run.page];
            graphics.bindTexture(EShaderStage::kFragment, 0, page.texture, m_sampler);
            graphics.setUniforms(EShaderStage::kFragment, kTextPageSlot, TextPage_t{.page = {page.sdf ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f}});
            graphics.draw(count, 1, run.first);
            ++stats.drawCalls;
        }
        i = std::max(end, i + 1);
    }
}

}  // namespace zigzag
