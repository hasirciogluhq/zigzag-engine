#pragma once

#include "engine/interface/i_graphics.hpp"
#include "engine/interface/i_shaders.hpp"
#include "engine/interface/render_types.hpp"
#include "engine/render/resources/shader_pair.hpp"
#include "engine/render/resources/target_pool.hpp"

#include <cstdint>
#include <string>

#include <glm/mat4x4.hpp>

namespace zigzag {

// The linear depth of a view's opaque scene (render_scene_depth.hlsl) for materials with sceneDepth. Nothing is
// loaded or made before the first view that needs it.
class CSceneDepth {
public:
    void destroy(IGraphics& graphics);
    // Between render passes: writes `depth` as linear view depth into a pooled R32F target of the same size.
    // Invalid: not possible yet (shader still compiling) or failed (error set).
    [[nodiscard]] GpuTextureHandle_t record(IGraphics& graphics, IShaders& shaders, CTargetPool& targets, GpuTextureHandle_t depth,
                                            uint32_t width, uint32_t height, const glm::mat4& projection, RenderStats_t& stats,
                                            std::string& error);
    [[nodiscard]] GpuSamplerHandle_t sampler() const { return m_sampler; }

private:
    [[nodiscard]] bool ensurePipeline(IGraphics& graphics, IShaders& shaders, std::string& error);

    CShaderPair m_shaders;
    GpuPipelineHandle_t m_pipeline;
    GpuSamplerHandle_t m_sampler;
    bool m_loaded = false;
};

}  // namespace zigzag
